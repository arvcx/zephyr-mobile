package com.zephyr.mobile

import android.animation.ValueAnimator
import android.app.Activity
import android.content.ClipData
import android.content.Intent
import android.net.Uri
import android.content.ClipboardManager
import android.content.Context
import android.content.DialogInterface
import android.content.pm.ActivityInfo
import android.content.res.ColorStateList
import android.content.res.Configuration
import android.text.Editable
import android.text.InputFilter
import android.text.method.PasswordTransformationMethod
import android.text.InputType
import android.text.SpannableString
import android.text.SpannableStringBuilder
import android.text.Spanned
import android.text.TextPaint
import android.text.TextWatcher
import android.text.method.LinkMovementMethod
import android.text.style.ClickableSpan
import android.text.style.ForegroundColorSpan
import android.view.WindowManager
import android.widget.AbsListView
import android.widget.AdapterView
import android.widget.ArrayAdapter
import android.widget.BaseAdapter
import android.widget.CheckBox
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.ListView
import android.widget.Switch
import java.io.File
import java.util.concurrent.Executors
import kotlin.math.roundToInt
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.ColorMatrix
import android.graphics.ColorMatrixColorFilter
import android.graphics.Paint
import android.graphics.Rect
import android.graphics.RectF
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.graphics.drawable.RippleDrawable
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.GestureDetector
import android.view.Gravity
import android.view.MotionEvent
import android.view.ScaleGestureDetector
import android.view.View
import android.view.ViewGroup
import android.view.accessibility.AccessibilityEvent
import android.widget.HorizontalScrollView
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.TextView

class MainActivity : Activity() {
    companion object {
        init { System.loadLibrary("zephyr_mobile") }
        private val vaultExecutor = LicenseRuntime.executor
        // The initial fleet/vault load gets its own lane: the shared
        // vaultExecutor also carries session commands and login retries
        // (which can sleep through long gate backoffs), and the fleet
        // screen must never wait behind those.
        private val fleetLoadExecutor = Executors.newSingleThreadExecutor()
        private val proxyExecutor = Executors.newSingleThreadExecutor()
        // Console polling is its own lane: a JNI call that copies a few
        // thousand records must never queue behind a license exchange.
        private val consoleExecutor = Executors.newSingleThreadExecutor()
        // Same default server as the desktop client (src/Core/LicenseEndpoint.cpp).
        // Stored XOR-obfuscated (key 0x5A) and decoded on first use so the
        // plaintext URL never lands in classes.dex as a string.
        private val DEFAULT_LICENSE_SERVER_BYTES = byteArrayOf(
            0x32.toByte(), 0x2E.toByte(), 0x2E.toByte(), 0x2A.toByte(), 0x60.toByte(),
            0x75.toByte(), 0x75.toByte(), 0x6B.toByte(), 0x69.toByte(), 0x74.toByte(),
            0x6F.toByte(), 0x6F.toByte(), 0x74.toByte(), 0x6B.toByte(), 0x62.toByte(),
            0x69.toByte(), 0x74.toByte(), 0x68.toByte(), 0x68.toByte(), 0x6B.toByte()
        )
        val DEFAULT_LICENSE_SERVER: String by lazy {
            String(
                ByteArray(DEFAULT_LICENSE_SERVER_BYTES.size) { i ->
                    (DEFAULT_LICENSE_SERVER_BYTES[i].toInt() xor 0x5A).toByte()
                },
                Charsets.UTF_8
            )
        }
    }
    private external fun protocolReady(): Boolean

    private data class Page(val title: String, val subtitle: String, val emptyTitle: String, val detail: String)
    private data class LogLine(val seq: Long, val level: Int, val subsystem: String,
                               val botId: Int, val botName: String, val message: String)
    private data class GrowRun(val text: String, val rgb: Int?)
    private val pages = listOf(
        Page("Bots", "Manage your fleet", "Your fleet, in one place", "Bot management and login are being ported to Android."),
        Page("List", "Fleet overview", "Bot list unavailable", "The fleet list will appear when the bot engine is available."),
        Page("Executor", "Lua scripting", "Script engine unavailable", "Lua execution and the editor are not connected yet."),
        Page("Console", "Events and messages", "No console connected", "Console messages will appear when the bot engine is available."),
        Page("World", "World viewer", "No world connected", "World rendering and movement are not available yet."),
        Page("Proxy", "SOCKS5 connections", "Proxy manager unavailable", "Proxy configuration and testing are not connected yet."),
        Page("Database", "Items and game data", "Item database unavailable", "The item catalogue is not connected yet."),
        Page("Settings", "Make Zephyr yours", "", "")
    )
    private val themes = linkedMapOf("Dark" to 0xffaab5ca.toInt(), "Light" to 0xff4169ae.toInt(), "Blue" to 0xff5d9dff.toInt(), "Red" to 0xffe57578.toInt(), "Purple" to 0xffb496ef.toInt(), "Green" to 0xff75bd9a.toInt())
    // The client's text palette, ported from src/Game/Text/ColorCodes.cpp. The
    // Console renders these instead of stripping them, because a Growtopia log
    // line carries its own colour and the PC console honours it.
    private val growtopiaColors: Map<Char, Int> = mapOf(
        '0' to 0xFFFFFF, '1' to 0xADF4FF, '2' to 0x49FC00, '3' to 0xBFDAFF,
        '4' to 0xFF271D, '5' to 0xEBB7FF, '6' to 0xFFCA6F, '7' to 0xE6E6E6,
        '8' to 0xFF9445, '9' to 0xFFEE7D, '!' to 0xD1FFF9, '@' to 0xFFCDC9,
        '#' to 0xFF8FF3, '$' to 0xFFFCC5, '^' to 0xB5FF97, '&' to 0xFEEBFF,
        'w' to 0xFFFFFF, 'o' to 0xFCE6BA, 'p' to 0xFFDFF1, 'b' to 0x000000,
        'q' to 0x0C60A4, 'e' to 0x19B9FF, 'r' to 0x6FD357, 't' to 0x2F830D,
        'a' to 0x515151, 's' to 0x9E9E9E, 'c' to 0x50FFFF
    )
    private var selected = 0
    // When set, the Bots page shows this bot's detail screen instead of the
    // list. The list stays one compact row per bot; every setting lives here.
    private var detailBotId: String? = null
    // Custom popups currently on screen (ours, in the activity window).
    private val openPopups = mutableListOf<ZephyrDialog>()
    // Text field of the bulk-proxy form, filled by the .txt file picker.
    private var bulkProxyField: android.widget.EditText? = null
    private var pendingNotificationBot: String? = null
    private val proxyTestResults = mutableMapOf<String, String>()
    private var itemQuery = ""
    private var itemResults: List<String>? = null
    private var itemSearchMessage = "Search by item name or exact ID."
    private var itemSearchRunning = false
    private lateinit var themeName: String
    private var accent = 0
    private var light = false
    private var background = 0
    private var surface = 0
    private var foreground = 0
    private var muted = 0
    private var border = 0
    private lateinit var root: LinearLayout
    private lateinit var content: LinearLayout
    private lateinit var pageScroll: ScrollView
    private lateinit var consoleHost: FrameLayout
    private lateinit var navigation: LinearLayout
    private lateinit var navScroll: HorizontalScrollView
    private val protocolOk by lazy { protocolReady() }
    private lateinit var vault: VaultStore
    private var fleet: VaultData? = null
    private var vaultError: String? = null
    // Fleet load attempts: generation guards against a late completion of a
    // superseded attempt clobbering state; slow flips the skeleton's retry
    // affordance on once an attempt has been running ~8s.
    private var fleetLoadGeneration = 0
    private var fleetLoadSlow = false
    private var saving = false
    private val statusHandler = Handler(Looper.getMainLooper())
    private val botStatusViews = mutableMapOf<String, TextView>()
    private val botOverviewViews = mutableMapOf<String, TextView>()
    private val botDotViews = mutableMapOf<String, ImageView>()
    // Raw botListInfo strings for the List table page, keyed by bot id.
    private val listInfoCache = mutableMapOf<String, String>()
    private var lastLicenseState: LicenseResult? = null

    // Executor state survives page switches: the native engine keeps the script
    // running while the user is elsewhere, and the status poll resumes on return.
    private var executorSelected = ""
    private var executorEditor: EditText? = null
    private var executorStatus: TextView? = null
    private var executorRunButton: TextView? = null
    private var executorStopButton: TextView? = null
    private var executorBotButton: TextView? = null
    private var executorList: ListView? = null
    private var executorAdapter: ArrayAdapter<String>? = null
    private var executorFiles: List<String> = emptyList()
    private var executorBusy = false
    private var executorBoundBot: String? = null
    // While the system browser holds the Google sign-in, the dialog that will
    // finish the bot. onNewIntent completes it when grow:// comes back.
    private var pendingGoogleSignIn: PendingGoogleSignIn? = null
    // Set when the current bot form session captured a token via Google
    // sign-in; cleared every time botForm opens, read at save for source.
    private var formGoogleCaptured = false
    private class PendingGoogleSignIn(val rid: String, val mac: String, val wk: String,
                                      val onToken: (String) -> Unit)
    private val executorTick = object : Runnable {
        override fun run() {
            if (selected != 2) return
            refreshExecutorStatus()
            statusHandler.postDelayed(this, 800)
        }
    }

    // Console state survives page switches: the native ring keeps collecting
    // while the user is elsewhere, and consoleLastSeq is the read cursor.
    private val consoleLines = ArrayList<LogLine>()
    private val consoleMaxLines = 5000
    private var consoleLastSeq = 0L
    private var consolePaused = false
    private var consoleAutoScroll = true
    private var consoleSource = 0
    private var consoleQuery = ""
    private var consoleUnseen = 0
    private var consoleFetching = false
    private var consoleAdapter: ConsoleAdapter? = null
    private var consoleList: ListView? = null
    private var consoleCount: TextView? = null
    private var consolePauseButton: TextView? = null
    private var consoleAutoButton: TextView? = null
    private var consoleJumpButton: View? = null
    private var consoleSourceButton: TextView? = null
    private var consoleBotButton: TextView? = null
    private var consoleEmpty: View? = null
    private var consoleFiltered: List<LogLine> = emptyList()
    private var consoleBotFilter = 0
    private val consoleBotNames = LinkedHashMap<Int, String>()
    private var consoleGeneration = 0
    private var consoleScrollSuppressed = false
    private val consoleTick = object : Runnable {
        override fun run() {
            if (selected != 3) return
            refreshConsole()
            statusHandler.postDelayed(this, 700)
        }
    }
    private val statusTick = object : Runnable {
        override fun run() {
            if (selected == 0 || selected == 1) botStatusViews.forEach { (id, view) ->
                val label = botStatusLabel(id)
                view.text = label
                view.setTextColor(botStatusColorForLabel(label))
                view.typeface = if (label == "(BANNED)") Typeface.DEFAULT_BOLD else Typeface.DEFAULT
                botDotViews[id]?.let { applyStatusDot(it, label) }
            }
            if (selected == 0) botOverviewViews.forEach { (id, view) ->
                val line = botOverviewText(id)
                view.text = line
                view.visibility = if (line.isNotEmpty()) View.VISIBLE else View.GONE
            }
            val current = LicenseRuntime.state
            if (BuildConfig.LOGIN_PROBE && current != lastLicenseState) {
                lastLicenseState = current
                if (!saving && (selected == 0 || selected == 1 || selected == 6 || selected == 7)) renderPage(false)
            }
            statusHandler.postDelayed(this, 1000)
        }
    }

    // List table refresh (worldTick pattern): fetch every bot's list info on
    // the session worker, re-render, repeat every 5s while the page is up.
    private val listInfoTick = object : Runnable {
        override fun run() {
            if (selected != 1 || detailBotId != null) return
            val data = fleet ?: return
            val ids = data.bots.map { it.id }
            vaultExecutor.execute {
                ids.forEach { id ->
                    val info = runCatching { BotSessions.botListInfo(id) }.getOrNull()
                    if (info != null) listInfoCache[id] = info else listInfoCache.remove(id)
                }
                runOnUiThread {
                    if (!isDestroyed && selected == 1 && detailBotId == null) {
                        renderPage(false)
                        statusHandler.postDelayed(this, 5000)
                    }
                }
            }
        }
    }

    override fun onCreate(state: Bundle?) {
        super.onCreate(state)
        selected = state?.getInt("page", 0)?.coerceIn(0, pages.lastIndex) ?: 0
        themeName = getPreferences(MODE_PRIVATE).getString("theme", "Dark") ?: "Dark"
        if (!themes.containsKey(themeName)) themeName = "Dark"
        render()
        loadFleet()
    }
    // Initial (and retry) fleet/vault load, on its own executor lane — see
    // fleetLoadExecutor. Results post back to the UI thread exactly as the
    // inline onCreate load did; the generation check drops completions from
    // superseded attempts (e.g. a retry that started a newer attempt).
    private fun loadFleet() {
        val generation = ++fleetLoadGeneration
        fleetLoadSlow = false
        statusHandler.postDelayed({
            if (!isDestroyed && generation == fleetLoadGeneration && fleet == null && vaultError == null) {
                fleetLoadSlow = true
                if (selected == 0 || selected == 1 || selected == 4 || selected == 5 || detailBotId != null) {
                    renderPage(false)
                }
            }
        }, 8000)
        fleetLoadExecutor.execute {
            val result = runCatching { vault = VaultStore(applicationContext); vault.load() }
            if (result.isSuccess && BuildConfig.LOGIN_PROBE) LicenseRuntime.restore(applicationContext, vault)
            result.onSuccess { DiscordRpc.restore(it) }
            runOnUiThread {
                if (!isDestroyed && generation == fleetLoadGeneration) {
                    result.onSuccess { fleet = it }.onFailure { vaultError = "Saved fleet data could not be opened. No data was changed." }
                    fleetLoadSlow = false
                    if (selected == 0 || selected == 1 || selected == 5) renderPage(false)
                }
            }
        }
    }
    override fun onStart() {
        super.onStart(); statusHandler.post(statusTick)
        if (selected == 3) { statusHandler.removeCallbacks(consoleTick); statusHandler.post(consoleTick) }
        if (selected == 2) { statusHandler.removeCallbacks(executorTick); statusHandler.post(executorTick) }
    }
    override fun onStop() {
        statusHandler.removeCallbacks(statusTick); statusHandler.removeCallbacks(consoleTick)
        statusHandler.removeCallbacks(listInfoTick)
        statusHandler.removeCallbacks(executorTick); statusHandler.removeCallbacks(worldTick); super.onStop()
    }

    override fun onSaveInstanceState(outState: Bundle) {
        outState.putInt("page", selected)
        super.onSaveInstanceState(outState)
    }
    private fun render() {
        light = themeName == "Light"
        accent = themes.getValue(themeName)
        background = color(if (light) "#F4F5F7" else "#101114")
        surface = color(if (light) "#FFFFFF" else "#1A1C21")
        foreground = color(if (light) "#1D2027" else "#F1F2F5")
        muted = color(if (light) "#626A78" else "#A0A7B4")
        border = color(if (light) "#DDE0E6" else "#30343D")
        window.statusBarColor = background
        window.navigationBarColor = background
        @Suppress("DEPRECATION")
        window.decorView.systemUiVisibility = if (light) View.SYSTEM_UI_FLAG_LIGHT_STATUS_BAR or View.SYSTEM_UI_FLAG_LIGHT_NAVIGATION_BAR else 0
        root = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setBackgroundColor(this@MainActivity.background) }
        setContentView(root)
        val statusInset = resources.getDimensionPixelSize(
            resources.getIdentifier("status_bar_height", "dimen", "android")).coerceAtLeast(dp(24))
        val header = LinearLayout(this).apply {
            gravity = Gravity.CENTER_VERTICAL
            setPadding(dp(18), statusInset + dp(4), dp(18), dp(8))
        }
        val mark = ImageView(this).apply {
            val options = BitmapFactory.Options().apply { inSampleSize = 8 }
            setImageBitmap(BitmapFactory.decodeResource(resources, R.drawable.zephyr_logo, options))
            scaleType = ImageView.ScaleType.CENTER_CROP
            contentDescription = "Zephyr"
        }
        header.addView(mark, LinearLayout.LayoutParams(dp(42), dp(42)))
        val titles = vertical().apply { setPadding(dp(12), 0, 0, 0) }
        titles.addView(text("Zephyr", 19f, foreground, true))
        header.addView(titles, LinearLayout.LayoutParams(0, -2, 1f))
        // Discord invite for the Zephyr community server.
        val discordButton = ImageView(this).apply {
            setImageResource(R.drawable.ic_discord)
            contentDescription = "Join our Discord"
            setPadding(dp(10), dp(10), dp(10), dp(10))
            background = shape(surface, 20, border)
            isClickable = true; isFocusable = true
            setOnClickListener {
                try {
                    startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("https://discord.gg/GUZtptNGkw")))
                } catch (_: RuntimeException) { message("Could not open the Discord invite") }
            }
        }
        header.addView(discordButton, LinearLayout.LayoutParams(dp(44), dp(44)))
        root.addView(header)
        navScroll = HorizontalScrollView(this).apply { isHorizontalScrollBarEnabled = false; isFillViewport = false }
        navigation = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; setPadding(dp(14), 0, dp(14), dp(8)) }
        navScroll.addView(navigation); root.addView(navScroll)
        val divider = View(this).apply { setBackgroundColor(border) }
        root.addView(divider, LinearLayout.LayoutParams(-1, dp(1)))
        pageScroll = ScrollView(this).apply { isFillViewport = true; isVerticalScrollBarEnabled = false }
        // Cap the reading column on tablets/foldables instead of stretching
        // cards edge to edge; phones keep the usual 20dp inset. The World
        // page goes (near) full-bleed instead, so landscape has no black bars.
        val sidePadDp = if (selected == 4) 14 else ((resources.configuration.screenWidthDp - 720).coerceAtLeast(40) / 2)
        content = vertical().apply { setPadding(dp(sidePadDp), dp(16), dp(sidePadDp), dp(24)) }
        pageScroll.addView(content); root.addView(pageScroll, LinearLayout.LayoutParams(-1, 0, 1f))
        // The Console owns the whole content area: a fixed list with its own
        // scrolling inside the page ScrollView would fight the parent for drags.
        consoleHost = FrameLayout(this).apply { visibility = View.GONE }
        root.addView(consoleHost, LinearLayout.LayoutParams(-1, 0, 1f))
        renderNavigation(); renderPage(false)
    }
    // Landscape is a World-page-only state: leaving that tab (main nav or
    // back-to-first-page) returns the activity to portrait, then re-renders
    // once the new metrics settle — same delayed pattern as the World
    // page's own orientation toggle. Entering World never calls this.
    private fun forcePortraitAfterLeavingWorld() {
        val wasLandscape = resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE
        requestedOrientation = ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
        // Only an actual orientation change needs the metrics re-render; a
        // portrait-to-portrait tab switch must not rebuild the page under
        // the user 300ms later.
        if (wasLandscape) statusHandler.postDelayed({ if (!isDestroyed) renderPage(false) }, 300)
    }

    private fun renderNavigation() {
        navigation.removeAllViews()
        pages.forEachIndexed { index, page ->
            val active = index == selected
            val item = text(page.title, 14f, if (active) foreground else muted, active).apply {
                gravity = Gravity.CENTER; minHeight = dp(48); setPadding(dp(16), 0, dp(16), 0)
                background = shape(if (active) surface else Color.TRANSPARENT, 12, if (active) border else Color.TRANSPARENT)
                contentDescription = page.title + if (active) ", selected" else ""
                setOnClickListener {
                    if (selected != index) {
                        selected = index
                        if (index != 4) forcePortraitAfterLeavingWorld()
                        renderNavigation(); renderPage(true)
                    }
                }
            }
            navigation.addView(item)
            if (active) item.post { navScroll.smoothScrollTo((item.left - dp(32)).coerceAtLeast(0), 0) }
        }
    }
    private fun renderPage(animate: Boolean) {
        val console = selected == 3
        pageScroll.visibility = if (console) View.GONE else View.VISIBLE
        consoleHost.visibility = if (console) View.VISIBLE else View.GONE
        if (console) {
            consolePage()
            val target: View = consoleHost
            if (animate && ValueAnimator.areAnimatorsEnabled()) {
                target.alpha = 0f; target.translationY = dp(8).toFloat()
                target.animate().alpha(1f).translationY(0f).setDuration(180).start()
            } else { target.alpha = 1f; target.translationY = 0f }
            target.sendAccessibilityEvent(AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED)
            return
        }
        statusHandler.removeCallbacks(consoleTick)
        statusHandler.removeCallbacks(executorTick)
        statusHandler.removeCallbacks(worldTick)
        statusHandler.removeCallbacks(listInfoTick)
        stopMoveRepeat()
        worldCanvas = null; worldNameView = null; worldInfoView = null
        worldOverlayHost = null; hotbarSlotViews.clear()
        hotbarIconViews.clear(); hotbarFallbackViews.clear(); actionIconView = null; actionFallbackView = null
        shownDialogSeq = 0L; dismissedDialogSeq = 0L; dialogOverlay = null; currentDialog = null
        lastWorldPlayers = emptyList()
        consoleAdapter = null; consoleList = null; consoleCount = null
        consolePauseButton = null; consoleJumpButton = null
        consoleSourceButton = null; consoleBotButton = null; consoleAutoButton = null
        consoleEmpty = null; consoleHost.removeAllViews()
        executorEditor = null; executorStatus = null; executorRunButton = null
        executorStopButton = null; executorBotButton = null; executorList = null
        executorAdapter = null
        content.removeAllViews()
        botStatusViews.clear(); botOverviewViews.clear(); botDotViews.clear()
        val detailId = detailBotId
        if (detailId != null) {
            val bot = fleet?.bots?.firstOrNull { it.id == detailId }
            if (bot != null) {
                botDetailPage(bot)
                if (animate && ValueAnimator.areAnimatorsEnabled()) {
                    content.alpha = 0f; content.translationY = dp(8).toFloat()
                    content.animate().alpha(1f).translationY(0f).setDuration(180).start()
                } else { content.alpha = 1f; content.translationY = 0f }
                content.sendAccessibilityEvent(AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED)
                return
            }
            detailBotId = null
        }
        val page = pages[selected]
        // Landscape World is a full-height canvas view: the portrait title
        // block would eat the short landscape height, so skip it there only.
        val hideTitleBlock = selected == 4 &&
            resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE
        if (!hideTitleBlock) {
            // iOS large title: big semibold title, quiet subtitle directly
            // under it, no decorative accent bar.
            content.addView(text(page.title, 28f, foreground, true))
            content.addView(text(page.subtitle, 15f, muted).apply { setPadding(0, dp(2), 0, 0) })
        }
        when (selected) {
            0 -> botsPage()
            1 -> listTablePage()
            2 -> executorPage()
            4 -> worldPage()
            5 -> proxyPage()
            6 -> databasePage()
            pages.lastIndex -> settingsPage()
            else -> unavailablePage(page)
        }
        if (animate && ValueAnimator.areAnimatorsEnabled()) {
            content.alpha = 0f; content.translationY = dp(8).toFloat()
            content.animate().alpha(1f).translationY(0f).setDuration(180).start()
        } else { content.alpha = 1f; content.translationY = 0f }
        content.sendAccessibilityEvent(AccessibilityEvent.TYPE_WINDOW_STATE_CHANGED)
        if (selected == 2) statusHandler.post(executorTick)
    }
    private fun unavailablePage(page: Page) {
        val banner = vertical().apply { setPadding(dp(20), dp(20), dp(20), dp(20)); background = shape(surface, 16, border) }
        banner.addView(text("ANDROID PORT", 10f, accent, true).apply { letterSpacing = .1f })
        banner.addView(text(page.emptyTitle, 20f, foreground, true).apply { setPadding(0, dp(14), 0, 0) })
        banner.addView(text(page.detail, 14f, muted).apply { setLineSpacing(dp(3).toFloat(), 1f); setPadding(0, dp(9), 0, 0) })
        content.addView(banner, spaced(top = 24))
        val status = vertical().apply { setPadding(dp(18), dp(16), dp(18), dp(16)); background = shape(surface, 16, border) }
        status.addView(text("NATIVE ENGINE", 10f, muted, true).apply { letterSpacing = .1f })
        status.addView(text(if (protocolOk) "Protocol check passed" else "Protocol check failed", 14f, if (protocolOk) accent else color("#E87878"), true).apply { setPadding(0, dp(8), 0, 0) })
        status.addView(text("This page is not connected yet. Bot login remains experimental.", 13f, muted).apply { setPadding(0, dp(6), 0, 0) })
        content.addView(status, spaced(top = 12))
    }
    private fun card(): LinearLayout = vertical().apply {
        setPadding(dp(14), dp(10), dp(14), dp(10)); background = shape(surface, 16, border)
        elevation = dp(2).toFloat()
    }
    private fun action(label: String, primary: Boolean = false, onClick: () -> Unit): TextView =
        text(label, 14f, if (primary) (if (light) Color.WHITE else background) else foreground, true).apply {
            gravity = Gravity.CENTER; minHeight = dp(44); setPadding(dp(16), dp(6), dp(16), dp(6))
            val fill = shape(if (primary) accent else surface, 12, if (primary) Color.TRANSPARENT else border)
            background = RippleDrawable(
                ColorStateList.valueOf(if (light) Color.argb(28, 0, 0, 0) else Color.argb(46, 255, 255, 255)),
                fill, null)
            isEnabled = !saving
            alpha = if (saving) .5f else 1f
            setOnClickListener { if (!saving) onClick() }
        }
    private fun showVaultState(): Boolean {
        if (vaultError != null) {
            val error = card(); error.addView(text("Fleet storage unavailable", 18f, foreground, true))
            error.addView(text(vaultError!!, 14f, muted).apply { setPadding(0, dp(8), 0, 0) })
            content.addView(error, spaced(24)); return false
        }
        if (fleet == null) {
            // Skeleton loading state (iOS grouped style): the page title
            // block above stays put; below it a grouped card previews the
            // bot rows, with a quiet spinner + caption underneath. After
            // ~8s the same card area offers a Retry (see loadFleet).
            val skeleton = vertical().apply {
                background = shape(surface, 16, border)
                elevation = dp(2).toFloat()
            }
            repeat(3) { rowIndex ->
                val row = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    gravity = Gravity.CENTER_VERTICAL
                    setPadding(dp(16), dp(14), dp(16), dp(14))
                }
                row.addView(View(this@MainActivity).apply {
                    background = shape(border, 22)
                }, LinearLayout.LayoutParams(dp(44), dp(44)))
                val bars = vertical().apply { setPadding(dp(12), 0, 0, 0) }
                bars.addView(View(this@MainActivity).apply { background = shape(border, 6) },
                    LinearLayout.LayoutParams(-1, dp(13)))
                bars.addView(View(this@MainActivity).apply { background = shape(border, 5) },
                    LinearLayout.LayoutParams(dp(132), dp(10)).apply { topMargin = dp(8) })
                row.addView(bars, LinearLayout.LayoutParams(0, -2, 1f))
                skeleton.addView(row)
                if (rowIndex < 2) {
                    skeleton.addView(View(this@MainActivity).apply { setBackgroundColor(border) },
                        LinearLayout.LayoutParams(-1, dp(1)).apply { marginStart = dp(72); marginEnd = dp(16) })
                }
            }
            content.addView(skeleton, spaced(16))
            val loading = vertical().apply { gravity = Gravity.CENTER_HORIZONTAL }
            loading.addView(ProgressBar(this).apply {
                indeterminateTintList = ColorStateList.valueOf(accent)
            }, LinearLayout.LayoutParams(dp(24), dp(24)).apply { topMargin = dp(18) })
            loading.addView(text("Opening your bots…", 13f, muted).apply {
                gravity = Gravity.CENTER; setPadding(0, dp(8), 0, 0)
            })
            if (fleetLoadSlow) {
                loading.addView(text("This is taking longer than usual.", 13f, muted).apply {
                    gravity = Gravity.CENTER; setPadding(0, dp(4), 0, 0)
                })
                loading.addView(action("Retry") {
                    loadFleet()
                    renderPage(false)
                }.apply { minHeight = dp(36); setPadding(dp(20), dp(4), dp(20), dp(4)); textSize = 13f },
                    LinearLayout.LayoutParams(-2, -2).apply { topMargin = dp(10) })
            }
            content.addView(loading)
            return false
        }
        return true
    }
    private fun botsPage() {
        if (!showVaultState()) return
        val data = fleet!!
        val addRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        addRow.addView(action("+  Add bot", true) { botForm(null) }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(6) })
        val bulkButton = action("Add bulk ltoken") { bulkLtokenForm() }.apply {
            textSize = 12.5f; maxLines = 1; setPadding(dp(8), dp(6), dp(8), dp(6))
        }
        addRow.addView(bulkButton, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(6) })
        content.addView(addRow, spaced(20))
        if (data.bots.isEmpty()) {
            val empty = card(); empty.addView(text("No bots yet", 18f, foreground, true))
            empty.addView(text("Add an account to prepare your fleet.", 14f, muted).apply { setPadding(0, dp(8), 0, 0) })
            content.addView(empty, spaced(12))
        }
        // iOS grouped list: one inset card holding every bot row, hairline
        // separators inset to after the avatar, disclosure chevron trailing.
        // Connect/Stop stays one tap away as a compact pill on the row;
        // everything else (farm, settings, edit/remove) lives on detail.
        // Fleet summary above the card (static per rebuild — connect/stop
        // completions already re-render; no extra tick loop for this).
        if (data.bots.isNotEmpty()) {
            val onlineCount = data.bots.count { BotSessions.hasSession(it.id) }
            val bannedCount = if (BuildConfig.LOGIN_PROBE) data.bots.count { BotSessions.botState(it.id) == 11 } else 0
            val summary = "${data.bots.size} bots · $onlineCount online" +
                if (bannedCount > 0) " · $bannedCount banned" else ""
            content.addView(text(summary, 13f, muted).apply { setPadding(dp(4), dp(10), dp(4), 0) })
        }
        if (data.bots.isNotEmpty()) {
            val listCard = vertical().apply {
                background = shape(surface, 16, border)
                elevation = dp(2).toFloat()
            }
            data.bots.forEachIndexed { botIndex, bot ->
                val row = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    gravity = Gravity.CENTER_VERTICAL
                    setPadding(dp(16), dp(12), dp(12), dp(12))
                }
                // Avatar by credential source: Google mark, ltoken letter, or
                // the Growtopia logo — all inside the same tinted circle plate.
                val avatar = FrameLayout(this).apply {
                    background = shape(Color.argb(46, Color.red(accent), Color.green(accent), Color.blue(accent)), 22)
                    contentDescription = bot.name
                    when {
                        bot.source == "google" -> addView(ImageView(this@MainActivity).apply {
                            setImageResource(R.drawable.google_g)
                            scaleType = ImageView.ScaleType.FIT_CENTER
                            setPadding(dp(7), dp(7), dp(7), dp(7))
                        }, FrameLayout.LayoutParams(-1, -1, Gravity.CENTER))
                        bot.loginType == "ltoken" -> addView(TextView(this@MainActivity).apply {
                            text = "T"; textSize = 15f; gravity = Gravity.CENTER
                            setTypeface(typeface, Typeface.BOLD); includeFontPadding = false
                            setTextColor(accent)
                        }, FrameLayout.LayoutParams(-1, -1, Gravity.CENTER))
                        else -> addView(ImageView(this@MainActivity).apply {
                            setImageResource(R.drawable.growtopia_logo)
                            scaleType = ImageView.ScaleType.FIT_CENTER
                            setPadding(dp(5), dp(5), dp(5), dp(5))
                        }, FrameLayout.LayoutParams(-1, -1, Gravity.CENTER))
                    }
                }
                row.addView(avatar, LinearLayout.LayoutParams(dp(44), dp(44)))
                val titles = vertical().apply { setPadding(dp(12), 0, dp(8), 0) }
                titles.addView(text(bot.name, 17f, foreground, true).apply {
                    maxLines = 1; ellipsize = android.text.TextUtils.TruncateAt.END
                })
                val proxy = data.proxies.firstOrNull { it.id == bot.proxyId }?.name ?: "Direct"
                val kind = if (bot.loginType == "growid") "GrowID" else "ltoken"
                val sub = kind + "  ·  " + proxy + if (bot.serverOverride.isNotEmpty()) "  ·  GTPS" else ""
                titles.addView(text(sub, 13f, muted).apply {
                    maxLines = 1; ellipsize = android.text.TextUtils.TruncateAt.END; setPadding(0, dp(3), 0, 0)
                })
                val statusRow = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    gravity = Gravity.CENTER_VERTICAL
                    setPadding(0, dp(4), 0, 0)
                }
                val statusLabelText = if (BuildConfig.LOGIN_PROBE) botStatusLabel(bot.id) else "Saved locally; bot engine unavailable"
                val statusInk = if (BuildConfig.LOGIN_PROBE) botStatusColorForLabel(statusLabelText) else accent
                val dot = ImageView(this).apply {
                    scaleType = ImageView.ScaleType.FIT_CENTER
                    if (BuildConfig.LOGIN_PROBE) {
                        applyStatusDot(this, statusLabelText)
                    } else {
                        setImageResource(R.drawable.ic_dot_ring)
                        imageTintList = ColorStateList.valueOf(muted)
                    }
                }
                statusRow.addView(dot, LinearLayout.LayoutParams(dp(12), dp(12)))
                val status = text(statusLabelText, 13f, statusInk, statusLabelText == "(BANNED)").apply {
                    setPadding(dp(6), 0, 0, 0); maxLines = 1
                }
                statusRow.addView(status, LinearLayout.LayoutParams(0, -2, 1f))
                titles.addView(statusRow)
                // Session overview (uptime · ping · world): GONE with no live
                // info so offline rows keep today's exact height; the 1s
                // statusTick refreshes it in place.
                val overview = text(if (BuildConfig.LOGIN_PROBE) botOverviewText(bot.id) else "", 12f, muted).apply {
                    maxLines = 1; ellipsize = android.text.TextUtils.TruncateAt.END
                    setPadding(0, dp(2), 0, 0)
                    visibility = if (text.isNotEmpty()) View.VISIBLE else View.GONE
                }
                titles.addView(overview)
                row.addView(titles, LinearLayout.LayoutParams(0, -2, 1f))
                if (BuildConfig.LOGIN_PROBE) {
                    botStatusViews[bot.id] = status
                    botOverviewViews[bot.id] = overview
                    botDotViews[bot.id] = dot
                    val hasSession = BotSessions.hasSession(bot.id)
                    val pill = action(if (hasSession) "Stop / clear" else "Connect", !hasSession) {
                        if (hasSession) stopBot(bot.id) else startBot(bot.id)
                    }.apply {
                        minHeight = dp(36); textSize = 13f
                        setPadding(dp(14), dp(4), dp(14), dp(4))
                    }
                    row.addView(pill)
                }
                row.addView(ImageView(this).apply {
                    setImageResource(R.drawable.ic_chevron_right)
                    scaleType = ImageView.ScaleType.FIT_CENTER
                    imageTintList = ColorStateList.valueOf(muted)
                }, LinearLayout.LayoutParams(dp(20), dp(20)).apply { marginStart = dp(6) })
                row.setOnClickListener {
                    invExpanded = false
                    detailBotId = bot.id
                    renderPage(true)
                }
                listCard.addView(row)
                if (botIndex < data.bots.lastIndex) {
                    listCard.addView(View(this).apply { setBackgroundColor(border) },
                        LinearLayout.LayoutParams(-1, dp(1)).apply { marginStart = dp(72); marginEnd = dp(16) })
                }
            }
            content.addView(listCard, spaced(12))
        }
    }
    // -----------------------------------------------------------------------
    // List tab: the PC-style bot table as two-line grouped rows (name/stats
    // so every field fits a portrait phone), refreshed by listInfoTick.
    // -----------------------------------------------------------------------
    private fun listTablePage() {
        if (!showVaultState()) return
        val data = fleet!!
        statusHandler.removeCallbacks(listInfoTick)
        statusHandler.post(listInfoTick)
        if (data.bots.isEmpty()) {
            val empty = card()
            empty.addView(text("No bots yet", 18f, foreground, true))
            empty.addView(text("Add an account to prepare your fleet.", 14f, muted).apply { setPadding(0, dp(8), 0, 0) })
            content.addView(empty, spaced(12))
            return
        }
        // Two-line grouped rows (no horizontal scrolling): line 1 is the bot
        // name with its state at the right edge; line 2 carries every stat
        // as one labelled, ellipsised string that fits a portrait phone.
        val tableCard = vertical().apply {
            background = shape(surface, 16, border)
            elevation = dp(2).toFloat()
        }
        data.bots.forEachIndexed { botIndex, bot ->
            val fields = listInfoCache[bot.id]?.split('\t')
            fun f(i: Int): String = fields?.getOrNull(i) ?: ""
            val route = data.proxies.firstOrNull { it.id == bot.proxyId }?.name ?: "Direct"
            val level = if (f(1) == "1" && f(0).isNotEmpty()) f(0) else "-"
            val stateLabel = if (BuildConfig.LOGIN_PROBE) botStatusLabel(bot.id) else "Saved locally; bot engine unavailable"
            val stateInk = if (BuildConfig.LOGIN_PROBE) botStatusColorForLabel(stateLabel) else accent
            val cell = vertical().apply { setPadding(dp(12), dp(10), dp(12), dp(10)) }
            val line1 = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
            }
            line1.addView(text(bot.name, 15f, foreground, true).apply {
                maxLines = 1; ellipsize = android.text.TextUtils.TruncateAt.END
            }, LinearLayout.LayoutParams(0, -2, 1f))
            line1.addView(text(stateLabel, 13f, stateInk, stateLabel == "(BANNED)").apply {
                maxLines = 1; setPadding(dp(8), 0, 0, 0)
            })
            cell.addView(line1)
            // Awesomeness: the engine does not track it (no botListInfo field).
            val awesomeness = "-"
            val gems = if (f(3) == "1") {
                f(2).toLongOrNull()?.let { java.text.NumberFormat.getInstance(java.util.Locale.US).format(it) }
                    ?: f(2).ifEmpty { "-" }
            } else "-"
            val malady = f(6).ifEmpty { "-" }
            cell.addView(text("Route $route · Level $level · Awesomeness $awesomeness · Gems $gems · Malady $malady", 12f, muted).apply {
                maxLines = 1; ellipsize = android.text.TextUtils.TruncateAt.END
                setPadding(0, dp(3), 0, 0)
            })
            cell.setOnClickListener {
                invExpanded = false
                detailBotId = bot.id
                renderPage(false)
            }
            tableCard.addView(cell)
            if (botIndex < data.bots.lastIndex) {
                tableCard.addView(View(this).apply { setBackgroundColor(border) },
                    LinearLayout.LayoutParams(-1, dp(1)).apply { marginStart = dp(12); marginEnd = dp(12) })
            }
        }
        content.addView(tableCard, spaced(12))
    }
    // -----------------------------------------------------------------------
    // Bot detail (tap a list row): every per-bot setting lives here, so the
    // Bots list itself stays one compact row per bot.
    // -----------------------------------------------------------------------
    private fun botDetailPage(bot: BotRecord) {
        val data = fleet!!
        // iOS pushed-page header: back chevron + word top-left, the name as
        // the large title, kind/proxy as the muted subtitle under it.
        val backRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            minimumHeight = dp(44)
            isClickable = true; isFocusable = true
            contentDescription = "Back to bot list"
            setOnClickListener { detailBotId = null; renderPage(false) }
            addView(ImageView(this@MainActivity).apply {
                setImageResource(R.drawable.ic_chevron_left)
                scaleType = ImageView.ScaleType.FIT_CENTER
                imageTintList = ColorStateList.valueOf(accent)
            }, LinearLayout.LayoutParams(dp(20), dp(20)))
            addView(text("Bots", 17f, accent, true).apply { setPadding(dp(2), 0, 0, 0) })
        }
        content.addView(backRow)
        content.addView(text(bot.name, 32f, foreground, true).apply { setPadding(0, dp(6), 0, 0) })
        val proxy = data.proxies.firstOrNull { it.id == bot.proxyId }?.name ?: "Direct"
        val kind = if (bot.loginType == "growid") "GrowID" else "ltoken"
        val sub = kind + "  ·  " + proxy + if (bot.serverOverride.isNotEmpty()) "  ·  GTPS ${bot.serverOverride}" else ""
        content.addView(text(sub, 15f, muted).apply { setPadding(0, dp(4), 0, 0) })
        val status = text(if (BuildConfig.LOGIN_PROBE) botStatusText(bot.id) else "Saved locally; bot engine unavailable", 13f, accent)
            .apply { setPadding(0, dp(8), 0, 0) }
        if (BuildConfig.LOGIN_PROBE) botStatusViews[bot.id] = status
        content.addView(status)

        fun section(title: String): LinearLayout {
            val card = card()
            card.addView(text(title, 16f, foreground, true))
            content.addView(card, spaced(10))
            return card
        }
        fun stopTask(label: String, taskName: String) {
            vaultExecutor.execute {
                val ok = runCatching { BotSessions.stopPreset(bot.id, taskName) }.getOrDefault(false)
                runOnUiThread { if (!isDestroyed) { message(if (ok) "$label stopped" else "Could not stop $label"); renderPage(false) } }
            }
        }
        fun startPreset(label: String, preset: String) {
            vaultExecutor.execute {
                val problem = automationProblem(label, runCatching { BotSessions.automationGate(bot.id) }.getOrDefault(1))
                val ok = problem == null && runCatching { BotSessions.runPreset(bot.id, preset) }.getOrDefault(false)
                runOnUiThread { if (!isDestroyed) { message(problem ?: if (ok) "$label started" else "$label could not start; check its bag/settings"); renderPage(false) } }
            }
        }
        fun startTask(label: String, kind: String) {
            vaultExecutor.execute {
                val problem = automationProblem(label, runCatching { BotSessions.automationGate(bot.id) }.getOrDefault(1))
                val ok = problem == null && runCatching { BotSessions.startTask(bot.id, kind) }.getOrDefault(false)
                runOnUiThread { if (!isDestroyed) { message(problem ?: if (ok) "$label started" else "$label could not start; check its settings"); renderPage(false) } }
            }
        }
        // (automation toggles are collected into the compact grid below)

        val connection = section("Connection")
        if (BuildConfig.LOGIN_PROBE) {
            connection.addView(action(if (BotSessions.hasSession(bot.id)) "Stop / clear" else "Connect", true) {
                if (BotSessions.hasSession(bot.id)) stopBot(bot.id) else startBot(bot.id)
            }, spaced(10))
        } else {
            connection.addView(text("Bot engine is not linked in this build.", 12f, muted).apply { setPadding(0, dp(8), 0, 0) })
        }
        if (BuildConfig.FULL_BOT_PROBE) {
            connection.addView(action("Enter world") { worldForm(bot.id) }, spaced(8))
        }

        if (BuildConfig.FULL_BOT_PROBE) {
            val farm = section("Farm")
            val farmActions = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            farmActions.addView(action("Start Farm") { farmForm(bot.id) }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(6) })
            farmActions.addView(action("Stop Farm") {
                if (!BotSessions.requestFarm(bot.id, false)) message("Bot is not connected or a request is pending")
                else message("Stop requested")
            }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(6) })
            farm.addView(farmActions, spaced(10))

            val collect = section("Collect")
            val collectSwitch = Switch(this).apply {
                text = "Auto Collect"; setTextColor(this@MainActivity.foreground); textSize = 14f
                minHeight = dp(48); isChecked = bot.autoCollect; isEnabled = !saving
                setOnCheckedChangeListener { _, enabled -> setAutoCollect(bot.id, enabled) }
            }
            collect.addView(collectSwitch, spaced(8))
            collect.addView(text("Collects in world when enabled; requires automation access.", 12f, muted))
            collect.addView(action("Collect options") { collectOptionsForm(bot) }, spaced(8))

            // Inventory (desktop tab parity): collapsed dropdown by default so
            // it doesn't eat the detail page; tap the header to open.
            val inv = section("Inventory")
            val invHeader = inv.getChildAt(0) as TextView
            invHeader.text = "Inventory"
            setEndIcon(invHeader, if (invExpanded) R.drawable.ic_chevron_down else R.drawable.ic_chevron_right, 16, muted)
            invHeader.setOnClickListener {
                invExpanded = !invExpanded
                renderPage(false)
            }
            invHeader.contentDescription = if (invExpanded) "Inventory, expanded — tap to collapse" else "Inventory, collapsed — tap to expand"
            if (invExpanded) {
                if (!BotSessions.hasSession(bot.id)) {
                inv.addView(text("Bot is not connected", 13f, muted).apply { setPadding(0, dp(10), 0, 0) })
            } else {
                val snapLines = BotSessions.inventorySnapshot(bot.id)?.lines() ?: emptyList()
                val snapHead = snapLines.firstOrNull()?.split('\t')
                val capacity = snapHead?.getOrNull(0)?.toIntOrNull() ?: 0
                val usedSlots = snapHead?.getOrNull(1)?.toIntOrNull() ?: 0
                val entries = snapLines.drop(1).mapNotNull { line ->
                    val f = line.split('\t', limit = 5)
                    if (f.size >= 5) InvEntry(f[0].toIntOrNull() ?: 0, f[1].toIntOrNull() ?: 0,
                        f[2].toIntOrNull() ?: 0, f[3] == "1", f[4].ifEmpty { "Unknown item #${f[0]}" }) else null
                }.filter { it.id != 0 }
                if (capacity == 0) {
                    inv.addView(text("Bag not received yet", 13f, muted).apply { setPadding(0, dp(10), 0, 0) })
                    inv.addView(action("Request bag") {
                        queueInvAction(bot.id, 3, 0, 0, 0, "Asked the server for the bag")
                    }, spaced(8))
                } else if (entries.isEmpty()) {
                    inv.addView(text("Bag is empty", 13f, muted).apply { setPadding(0, dp(10), 0, 0) })
                } else {
                    val countRow = LinearLayout(this@MainActivity).apply {
                        orientation = LinearLayout.HORIZONTAL
                        gravity = Gravity.CENTER_VERTICAL
                        setPadding(0, dp(10), 0, 0)
                    }
                    countRow.addView(text("${entries.size} item stacks · $usedSlots of $capacity slots", 13f, muted)
                        .apply { layoutParams = LinearLayout.LayoutParams(0, -2, 1f) })
                    countRow.addView(action("Refresh") { renderPage(false) }.apply { minHeight = dp(40) })
                    inv.addView(countRow)
                    sliderField(inv, "Drop / Trash amount", 1, 200, 1, invQuantity, "") { invQuantity = it }
                    if (selectedInvId == null || entries.none { it.id == selectedInvId }) selectedInvId = entries.first().id
                    for (entry in entries) {
                        val selectedRow = entry.id == selectedInvId
                        val row = LinearLayout(this@MainActivity).apply {
                            orientation = LinearLayout.HORIZONTAL
                            gravity = Gravity.CENTER_VERTICAL
                            minimumHeight = dp(44)
                            setPadding(dp(10), dp(4), dp(10), dp(4))
                            background = shape(if (selectedRow) this@MainActivity.background else this@MainActivity.surface, 10,
                                if (selectedRow) this@MainActivity.border else Color.TRANSPARENT)
                            setOnClickListener { selectedInvId = entry.id; invStatusText = null; renderPage(false) }
                        }
                        row.addView(text(entry.id.toString(), 12.5f, muted, true).apply { setPadding(0, 0, dp(10), 0) })
                        row.addView(text("${entry.name} ×${entry.count}", 14f,
                            if (selectedRow) accent else foreground, selectedRow).apply {
                            layoutParams = LinearLayout.LayoutParams(0, -2, 1f)
                        })
                        inv.addView(row, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(2) })
                    }
                    val selectedEntry = entries.first { it.id == selectedInvId }
                    val actionCount = minOf(invQuantity, selectedEntry.count)
                    inv.addView(text("Selected amount: $actionCount of ${selectedEntry.count} in bag", 12.5f, muted)
                        .apply { setPadding(0, dp(8), 0, 0) })
                    val invButtons = LinearLayout(this@MainActivity).apply { orientation = LinearLayout.HORIZONTAL }
                    invButtons.addView(action("Wear") {
                        if (!selectedEntry.wearable) message("This item has no wearable slot")
                        else queueInvAction(bot.id, 2, selectedEntry.id, 0,
                            minOf(selectedEntry.clothingType, 6), "Wearing ${selectedEntry.name}")
                    }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(6) })
                    invButtons.addView(action("Drop", true) {
                        queueInvAction(bot.id, 0, selectedEntry.id, invQuantity, 0,
                            "Drop requested: $actionCount × ${selectedEntry.name}")
                    }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(6); marginEnd = dp(6) })
                    invButtons.addView(action("Trash") {
                        queueInvAction(bot.id, 1, selectedEntry.id, actionCount, 0,
                            "Trash requested: $actionCount × ${selectedEntry.name}")
                    }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(6) })
                    inv.addView(invButtons, spaced(10))
                }
                invStatusText?.let {
                    inv.addView(text(it, 12.5f, accent).apply { setPadding(0, dp(8), 0, 0) })
                }
                }
            }

            // Compact 2-column grid: each cell toggles its automation
            // (stop icon = running, tap again to stop); forms open on tap when off.
            val auto = section("Automation")
            val autoEntries = mutableListOf<Triple<String, Boolean, () -> Unit>>()
            fun entry(label: String, taskName: String, form: () -> Unit) {
                val running = BotSessions.presetRunning(bot.id, taskName)
                autoEntries += Triple(label, running) { if (running) stopTask(label, taskName) else form() }
            }
            entry("Place & Break", "place-break") { pnbForm(bot) }
            entry("Dirt Farm", "dirt-farm") { startPreset("Dirt Farm", "dirt-farm") }
            entry("Clear World", "auto-clear-world") { startPreset("Clear World", "auto-clear-world") }
            entry("No-Tile Farm", "no-tile-farm") { startPreset("No-Tile Farm", "no-tile-farm") }
            entry("Fish", "auto-fish") { fishForm(bot) }
            entry("Factory", "factory") { factoryForm(bot) }
            entry("Geiger", "auto-geiger") { geigerForm(bot) }
            entry("Cook", "auto-cook") { cookForm(bot) }
            entry("Malady", "auto-malady") { maladyForm(bot) }
            entry("Ghost Hunt", "auto-ghost") { ghostForm(bot) }
            val surgeryRunning = BotSessions.presetRunning(bot.id, "auto-surgery")
            autoEntries += Triple("Surgery", surgeryRunning) {
                if (surgeryRunning) stopTask("Surgery", "auto-surgery")
                else vaultExecutor.execute {
                    val problem = automationProblem("Surgery", runCatching { BotSessions.automationGate(bot.id) }.getOrDefault(1))
                    val ok = problem == null && runCatching { BotSessions.startTask(bot.id, "surgery") }.getOrDefault(false)
                    runOnUiThread { if (!isDestroyed) {
                        message(problem ?: if (ok) "Surgery started" else "Open a surgery dialog first (wrench a patient), then start")
                        renderPage(false)
                    } }
                }
            }
            val spamRunning = BotSessions.chatSpamRunning(bot.id)
            autoEntries += Triple("Chat Spam", spamRunning) {
                if (spamRunning) {
                    vaultExecutor.execute {
                        BotSessions.chatSpamToggle(bot.id, false)
                        runOnUiThread { if (!isDestroyed) { message("Chat Spam stopped"); renderPage(false) } }
                    }
                } else chatSpamForm(bot)
            }
            entry("Auto Buy WL", "auto-buy-wl") { autoBuyWlForm(bot) }
            entry("Rotation", "auto-warp-loop") { rotationForm(bot) }
            autoEntries.chunked(2).forEach { rowEntries ->
                val row = LinearLayout(this@MainActivity).apply { orientation = LinearLayout.HORIZONTAL }
                rowEntries.forEachIndexed { index, cell ->
                    val (label, running, act) = cell
                    val btn = action(label, running) { act() }.apply {
                        minHeight = dp(42); maxLines = 1
                        if (running) setStartIcon(this, R.drawable.ic_stop, 13, currentTextColor)
                    }
                    row.addView(btn, LinearLayout.LayoutParams(0, -2, 1f).apply {
                        marginEnd = if (index == 0 && rowEntries.size > 1) dp(6) else 0
                        marginStart = if (index == 1) dp(6) else 0
                    })
                }
                if (rowEntries.size == 1) row.addView(View(this@MainActivity), LinearLayout.LayoutParams(0, -2, 1f))
                auto.addView(row, spaced(8))
            }
            auto.addView(text("Surgery dialog: " + (BotSessions.lastDialogName(bot.id) ?: "none"), 12f, muted)
                .apply { setPadding(0, dp(6), 0, 0) })

            val ticks = section("Always-on helpers")
            val tickRow = LinearLayout(this@MainActivity).apply { orientation = LinearLayout.HORIZONTAL }
            tickRow.addView(action("Auto Buy Pack") { autoBuyPackForm(bot) },
                LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(6) })
            tickRow.addView(action("Auto Wear") { autoWearForm(bot) },
                LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(6) })
            ticks.addView(tickRow, spaced(10))
            ticks.addView(text(listOf(
                if (bot.autoBuyEnabled) "Buy Pack on · " + listOf("World Lock ×1", "World Lock ×10", "Signal Jammer")[bot.autoBuyPack.coerceIn(0, 2)] + " · ${bot.autoBuyGemsLimit} · ${bot.autoBuyStorageWorld}" else "Buy Pack off",
                if (bot.autoWearEnabled) "Wear on · item ${bot.autoWearItemId}" else "Wear off"
            ).joinToString("\n"), 12f, muted))
        }

        val account = section("Account")
        val accButtons = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        accButtons.addView(action("Edit") { if (BotSessions.hasSession(bot.id)) message("Stop the bot before editing") else botForm(bot) }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(6) })
        accButtons.addView(action("Remove") { if (BotSessions.hasSession(bot.id)) message("Stop the bot before removing") else confirmRemoveBot(bot) }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(6) })
        account.addView(accButtons, spaced(10))
    }

    private fun switchRow(label: String, initial: Boolean): Switch = Switch(this).apply {
        text = label; setTextColor(this@MainActivity.foreground); textSize = 14f
        minHeight = dp(48); isChecked = initial
    }

    private fun sliderField(container: LinearLayout, label: String, min: Int, max: Int, step: Int,
                            initial: Int, unit: String, onChange: (Int) -> Unit) {
        var value = initial.coerceIn(min, max)
        val valueLabel = text("$label — $value$unit", 13f, foreground, true).apply { setPadding(0, dp(12), 0, dp(4)) }
        container.addView(valueLabel)
        val slider = android.widget.SeekBar(this).apply {
            this.max = (max - min) / step
            progress = (value - min) / step
            contentDescription = label
            setOnSeekBarChangeListener(object : android.widget.SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: android.widget.SeekBar?, progress: Int, fromUser: Boolean) {
                    value = min + progress * step
                    valueLabel.text = "$label — $value$unit"
                    onChange(value)
                }
                override fun onStartTrackingTouch(bar: android.widget.SeekBar?) {}
                override fun onStopTrackingTouch(bar: android.widget.SeekBar?) {}
            })
        }
        container.addView(slider)
    }

    // Shared shape for automation config forms: scrollable fields, one
    // positive action, saver runs on the vault worker and reports back.
    private fun automationForm(title: String, positiveLabel: String, successMessage: String,
                               build: (LinearLayout) -> Unit, saver: ((Boolean) -> Unit) -> Unit) {
        val fields = vertical().apply { setPadding(dp(22), 0, dp(22), dp(10)) }
        build(fields)
        val scroll = ScrollView(this).apply { isFillViewport = false; addView(fields) }
        val dialog = dialogBuilder(title).setView(scroll).setNegativeButton("Cancel", null)
            .setPositiveButton(positiveLabel, null).create()
        dialog.setOnShowListener {
            val button = dialog.getButton(DialogInterface.BUTTON_POSITIVE)
            button.setOnClickListener {
                button.isEnabled = false
                saving = true
                saver { ok ->
                    runOnUiThread {
                        if (!isDestroyed) {
                            saving = false
                            val updated = runCatching { vault.load() }.getOrNull()
                            if (updated != null) fleet = updated
                            if (ok) { dialog.dismiss(); message(successMessage) }
                            else { button.isEnabled = true; message("Could not apply; check the fields and bot connection") }
                            renderPage(false)
                        }
                    }
                }
            }
        }
        dialog.show()
    }

    private fun autoWearForm(bot: BotRecord) {
        lateinit var enabled: Switch
        lateinit var itemId: android.widget.EditText
        lateinit var storage: android.widget.EditText
        automationForm("Auto Wear", "Save", "Auto Wear saved", build = { fields ->
            fields.addView(text("Puts this wearable on at every session start. Already in the bag: worn in place; otherwise fetched from the supplies world.", 13f, muted))
            enabled = switchRow("Enable Auto Wear", bot.autoWearEnabled).also { fields.addView(it) }
            itemId = formField(fields, "Item ID", if (bot.autoWearItemId == 0) "" else bot.autoWearItemId.toString(),
                numeric = true, hint = "Wearable item id, e.g. 98 for the Pickaxe")
            storage = formField(fields, "Supplies world", bot.autoWearStorageWorld,
                hint = "WORLD or WORLD|DOOR")
        }, saver = { done ->
            val id = itemId.text.toString().toIntOrNull()
            val world = storage.text.toString().trim()
            if (enabled.isChecked && (id == null || id !in 1..65535 || world.isEmpty())) {
                message("Enter an item ID and supplies world"); done(false); return@automationForm
            }
            vaultExecutor.execute {
                val ok = runCatching {
                    BotSessions.setAutoWear(vault, bot.id, enabled.isChecked, id ?: 0, world)
                }.getOrDefault(false)
                done(ok)
            }
        })
    }

    private fun geigerForm(bot: BotRecord) {
        lateinit var hunt: android.widget.EditText
        lateinit var pickup: android.widget.EditText
        lateinit var loot: android.widget.EditText
        lateinit var lootIds: android.widget.EditText
        var recharge = bot.geigerRechargeMin
        automationForm("Auto Geiger", "Save & Start", "Geiger started", build = { fields ->
            fields.addView(text("Hunts with the charged Geiger Counter: walks the world, follows readings, digs the prize.", 13f, muted))
            hunt = formField(fields, "Hunt world", bot.geigerHuntWorld)
            pickup = formField(fields, "Pickup world (optional)", bot.geigerPickupWorld)
            loot = formField(fields, "Loot world (optional)", bot.geigerLootWorld)
            lootIds = formField(fields, "Loot item IDs", bot.geigerLootIds, hint = "Comma-separated, with loot world")
            sliderField(fields, "Recharge cycle", 1, 60, 1, recharge, " min") { recharge = it }
        }, saver = { done ->
            vaultExecutor.execute {
                val saved = runCatching {
                    BotSessions.setGeiger(vault, bot.id, hunt.text.toString().trim(), pickup.text.toString().trim(),
                        loot.text.toString().trim(), lootIds.text.toString().trim(), recharge)
                }.getOrDefault(false)
                val started = saved && runCatching { BotSessions.startTask(bot.id, "geiger") }.getOrDefault(false)
                done(started)
            }
        })
    }

    private fun ghostForm(bot: BotRecord) {
        lateinit var world: android.widget.EditText
        lateinit var targets: android.widget.EditText
        lateinit var pickup: android.widget.EditText
        lateinit var storage: android.widget.EditText
        var misses = bot.ghostMaxMisses
        var shotMs = bot.ghostShotMs
        var idleSec = bot.ghostIdleSec
        automationForm("Ghost Hunt", "Save & Start", "Ghost Hunt started", build = { fields ->
            fields.addView(text("Equips Neutron Gun + Pack, lures a ghost by firing, places a jar on a solid block and captures it. Goggles optional.", 13f, muted))
            world = formField(fields, "Hunt world", bot.ghostWorld, hint = "Blank = current world")
            targets = formField(fields, "Target captures (0 = continuous)", bot.ghostTargetCount.toString(), numeric = true)
            sliderField(fields, "Consecutive misses", 1, 20, 1, misses, "") { misses = it }
            sliderField(fields, "Shot interval", 150, 2000, 50, shotMs, " ms") { shotMs = it }
            sliderField(fields, "Search timeout", 10, 600, 10, idleSec, " s") { idleSec = it }
            pickup = formField(fields, "Pickup world (optional)", bot.ghostPickupWorld, hint = "WORLD or WORLD|DOOR for jars/gear")
            storage = formField(fields, "Storage world (optional)", bot.ghostStorageWorld, hint = "WORLD or WORLD|DOOR for rewards")
        }, saver = { done ->
            val count = targets.text.toString().toIntOrNull() ?: -1
            if (count < 0) { message("Target captures must be 0 or more"); done(false); return@automationForm }
            vaultExecutor.execute {
                val saved = runCatching {
                    BotSessions.setGhost(vault, bot.id, world.text.toString().trim().uppercase(), count, misses,
                        shotMs, idleSec, pickup.text.toString().trim(), storage.text.toString().trim())
                }.getOrDefault(false)
                val started = saved && runCatching { BotSessions.startTask(bot.id, "ghost") }.getOrDefault(false)
                done(started)
            }
        })
    }

    private fun factoryForm(bot: BotRecord) {
        val fields = mutableMapOf<String, android.widget.EditText>()
        lateinit var world: android.widget.EditText
        lateinit var storage: android.widget.EditText
        fun num(fieldsBox: LinearLayout, key: String, label: String, initial: Int) {
            fields[key] = formField(fieldsBox, label, initial.toString(), numeric = true)
        }
        automationForm("Factory", "Save & Start", "Factory started", build = { box ->
            box.addView(text("Plants and harvests on a row plan: harvest, break, plant, grind wheat, store flour.", 13f, muted))
            world = formField(box, "Farm world", bot.factoryWorld)
            storage = formField(box, "Storage world", bot.factoryStorage)
            num(box, "seed", "Seed item ID", bot.factorySeed)
            num(box, "left", "Row left X", bot.factoryLeft)
            num(box, "right", "Row right X", bot.factoryRight)
            num(box, "floorY", "Floor Y", bot.factoryFloorY)
            num(box, "breakX", "Break tile X", bot.factoryBreakX)
            num(box, "breakY", "Break tile Y", bot.factoryBreakY)
            num(box, "grinderX", "Grinder X", bot.factoryGrinderX)
            num(box, "grinderY", "Grinder Y", bot.factoryGrinderY)
            num(box, "dropX", "Drop X", bot.factoryDropX)
            num(box, "dropY", "Drop Y", bot.factoryDropY)
            num(box, "threshold", "Store threshold", bot.factoryThreshold)
        }, saver = { done ->
            fun int(key: String): Int? = fields[key]?.text?.toString()?.toIntOrNull()
            val seed = int("seed"); val left = int("left"); val right = int("right"); val floorY = int("floorY")
            val breakX = int("breakX"); val breakY = int("breakY"); val grinderX = int("grinderX")
            val grinderY = int("grinderY"); val dropX = int("dropX"); val dropY = int("dropY"); val threshold = int("threshold")
            if (listOf(seed, left, right, floorY, breakX, breakY, grinderX, grinderY, dropX, dropY, threshold).any { it == null }) {
                message("Fill every numeric factory field"); done(false); return@automationForm
            }
            vaultExecutor.execute {
                val saved = runCatching {
                    BotSessions.setFactory(vault, bot.id, world.text.toString().trim(), storage.text.toString().trim(),
                        seed!!, left!!, right!!, floorY!!, breakX!!, breakY!!, grinderX!!, grinderY!!, dropX!!, dropY!!, threshold!!)
                }.getOrDefault(false)
                val started = saved && runCatching { BotSessions.startTask(bot.id, "factory") }.getOrDefault(false)
                done(started)
            }
        })
    }

    private fun cookForm(bot: BotRecord) {
        val recipes = listOf(
            "Apple Strudel", "Arroz Con Pollo", "BBQ Bacon Burger", "Berry Crepes", "Chips And Guacamole",
            "Chocolate Bunny", "Coconut Tart", "Composer's Cookie", "Deep-Fried Tropical Ice Cream", "Eggnog",
            "Eggs Benedict", "Flashback Flan", "Gemonade", "Gingerbread Cookie", "Glutton's Gazpacho",
            "Heart Cookies", "Homemade Fish Taco", "Hot Chocolate", "Magnifico Carne Guacamole", "Nutri-goop",
            "Pineapple Daiquiri", "Pineapple Pizza Slice", "Pineapple Turnover", "Primordial Soup", "Pumpkin Pie",
            "Skill Spice", "Sweet Potato Tots")
        lateinit var recipe: ZephyrSpinner
        lateinit var world: android.widget.EditText
        lateinit var ovens: android.widget.EditText
        lateinit var heat: ZephyrSpinner
        lateinit var seasoning: Switch
        lateinit var repeat: Switch
        lateinit var maxCycles: android.widget.EditText
        lateinit var storage: android.widget.EditText
        lateinit var cookX: android.widget.EditText
        lateinit var cookY: android.widget.EditText
        lateinit var output: android.widget.EditText
        automationForm("Cook", "Save & Start", "Cooking started", build = { fields ->
            fields.addView(text("Cooks the selected recipe at your ovens, then stores the result.", 13f, muted))
            recipe = formSpinner(fields, "Recipe", recipes, recipes.indexOf(bot.cookRecipe).coerceAtLeast(0))
            world = formField(fields, "Cook world", bot.cookWorld)
            ovens = formField(fields, "Oven tiles", bot.cookOvens, hint = "x,y;x,y — e.g. 10,5;12,5")
            heat = formSpinner(fields, "Heat", listOf("Low", "Medium", "High"), (bot.cookHeat - 1).coerceIn(0, 2))
            seasoning = switchRow("Seasoning", bot.cookSeasoning).also { fields.addView(it) }
            repeat = switchRow("Repeat cycles", bot.cookRepeat).also { fields.addView(it) }
            maxCycles = formField(fields, "Max cycles (0 = ∞)", bot.cookMaxCycles.toString(), numeric = true)
            storage = formField(fields, "Storage world", bot.cookStorageWorld)
            cookX = formField(fields, "Cook spot X", bot.cookX.toString(), numeric = true)
            cookY = formField(fields, "Cook spot Y", bot.cookY.toString(), numeric = true)
            output = formField(fields, "Output world", bot.cookOutputWorld)
        }, saver = { done ->
            val maxC = maxCycles.text.toString().toIntOrNull()
            val cx = cookX.text.toString().toIntOrNull(); val cy = cookY.text.toString().toIntOrNull()
            if (maxC == null || cx == null || cy == null) { message("Fill max cycles and cook spot"); done(false); return@automationForm }
            vaultExecutor.execute {
                val saved = runCatching {
                    BotSessions.setCooking(vault, bot.id, recipes[recipe.selectedItemPosition],
                        world.text.toString().trim(), ovens.text.toString().trim(), heat.selectedItemPosition + 1,
                        seasoning.isChecked, repeat.isChecked, maxC, storage.text.toString().trim(), cx, cy,
                        output.text.toString().trim())
                }.getOrDefault(false)
                val started = saved && runCatching { BotSessions.startTask(bot.id, "cook") }.getOrDefault(false)
                done(started)
            }
        })
    }

    private fun maladyForm(bot: BotRecord) {
        val names = listOf("Chicken Feet", "Torn Punching Muscle", "Gem Cuts", "Grumbleteeth", "Brainworms",
            "Broken Heart", "Ecto-Bones", "Lupus", "Fatty Liver", "Chaos Infection", "Moldy Guts")
        lateinit var target: ZephyrSpinner
        lateinit var world: android.widget.EditText
        lateinit var chat: android.widget.EditText
        lateinit var x: android.widget.EditText
        lateinit var y: android.widget.EditText
        lateinit var otherX: android.widget.EditText
        lateinit var otherY: android.widget.EditText
        automationForm("Malady", "Save & Start", "Malady started", build = { fields ->
            fields.addView(text("Cures the selected malady: stands, chats, and works through the cure. Only the first five are verified on desktop right now.", 13f, muted))
            target = formSpinner(fields, "Malady", names, bot.maladyTarget.coerceIn(0, names.lastIndex))
            world = formField(fields, "World", bot.maladyWorld)
            chat = formField(fields, "Chat line", bot.maladyChat, hint = "Line said to raise the cure")
            x = formField(fields, "Stand X", bot.maladyX.toString(), numeric = true)
            y = formField(fields, "Stand Y", bot.maladyY.toString(), numeric = true)
            otherX = formField(fields, "Partner X", bot.maladyOtherX.toString(), numeric = true)
            otherY = formField(fields, "Partner Y", bot.maladyOtherY.toString(), numeric = true)
        }, saver = { done ->
            val xi = x.text.toString().toIntOrNull(); val yi = y.text.toString().toIntOrNull()
            val ox = otherX.text.toString().toIntOrNull(); val oy = otherY.text.toString().toIntOrNull()
            if (listOf(xi, yi, ox, oy).any { it == null }) { message("Fill all malady coordinates"); done(false); return@automationForm }
            vaultExecutor.execute {
                val saved = runCatching {
                    BotSessions.setMalady(vault, bot.id, target.selectedItemPosition, world.text.toString().trim(),
                        chat.text.toString().trim(), xi!!, yi!!, ox!!, oy!!)
                }.getOrDefault(false)
                val started = saved && runCatching { BotSessions.startTask(bot.id, "malady") }.getOrDefault(false)
                done(started)
            }
        })
    }

    private fun fishForm(bot: BotRecord) {
        lateinit var bait: android.widget.EditText
        lateinit var rod: android.widget.EditText
        lateinit var tileX: android.widget.EditText
        lateinit var tileY: android.widget.EditText
        lateinit var keep: android.widget.EditText
        lateinit var storage: android.widget.EditText
        lateinit var standX: android.widget.EditText
        lateinit var standY: android.widget.EditText
        automationForm("Fish", "Save & Start", "Fishing started", build = { fields ->
            fields.addView(text("Casts bait at the water tile and reels in the catch. Bait and rod must be verified fishing items you carry.", 13f, muted))
            bait = formField(fields, "Bait item ID", if (bot.fishBait == 0) "" else bot.fishBait.toString(), numeric = true)
            rod = formField(fields, "Rod item ID (0 = keep equipped)", bot.fishRod.toString(), numeric = true)
            tileX = formField(fields, "Water tile X", bot.fishTileX.toString(), numeric = true)
            tileY = formField(fields, "Water tile Y", bot.fishTileY.toString(), numeric = true)
            keep = formField(fields, "Keep item ID (0 = none)", bot.fishKeep.toString(), numeric = true)
            storage = formField(fields, "Storage world (optional)", bot.fishStorageWorld)
            standX = formField(fields, "Stand X (-1 = current)", bot.fishStandX.toString(), numeric = true)
            standY = formField(fields, "Stand Y (-1 = current)", bot.fishStandY.toString(), numeric = true)
        }, saver = { done ->
            fun int(f: android.widget.EditText) = f.text.toString().toIntOrNull()
            val vals = listOf(int(bait), int(rod), int(tileX), int(tileY), int(keep), int(standX), int(standY))
            if (vals.any { it == null }) { message("Fill all numeric fish fields"); done(false); return@automationForm }
            vaultExecutor.execute {
                val saved = runCatching {
                    BotSessions.setAutoFish(vault, bot.id, vals[0]!!, vals[1]!!, vals[2]!!, vals[3]!!, vals[4]!!,
                        storage.text.toString().trim(), vals[5]!!, vals[6]!!)
                }.getOrDefault(false)
                val started = saved && runCatching { BotSessions.runPreset(bot.id, "auto-fish") }.getOrDefault(false)
                done(started)
            }
        })
    }

    private fun rotationForm(bot: BotRecord) {
        lateinit var worlds: android.widget.EditText
        automationForm("Rotation", "Save", "Rotation worlds saved", build = { fields ->
            fields.addView(text("Worlds to cycle through, in order. Your saved world is added first when missing. At least two are needed.", 13f, muted))
            worlds = formField(fields, "Worlds", bot.rotationWorlds, hint = "WORLD1, WORLD2, WORLD3")
        }, saver = { done ->
            val text = worlds.text.toString().trim()
            val count = text.split(',').filter { it.isNotBlank() }.size
            if (count < 2) { message("Rotation needs at least two worlds"); done(false); return@automationForm }
            vaultExecutor.execute {
                val ok = runCatching { BotSessions.setRotationWorlds(vault, bot.id, text) }.getOrDefault(false)
                done(ok)
            }
        })
    }

    private fun autoBuyWlForm(bot: BotRecord) {
        lateinit var enabled: Switch
        lateinit var vending: android.widget.EditText
        lateinit var gems: android.widget.EditText
        lateinit var drop: android.widget.EditText
        automationForm("Auto Buy WL", "Save", "Auto Buy WL saved", build = { fields ->
            fields.addView(text("Buys a World Lock from a vending machine when gems pass the floor, then drops it at the drop world.", 13f, muted))
            enabled = switchRow("Enable Auto Buy WL", bot.autoBuyWlEnabled).also { fields.addView(it) }
            vending = formField(fields, "Vending world", bot.autoBuyWlVendingWorld)
            gems = formField(fields, "Gems floor", bot.autoBuyWlGems.toString(), numeric = true)
            drop = formField(fields, "Drop world (blank = buy world)", bot.autoBuyWlDropWorld)
        }, saver = { done ->
            val amount = gems.text.toString().toIntOrNull()
            if (amount == null || amount < 0) { message("Enter a gems floor"); done(false); return@automationForm }
            vaultExecutor.execute {
                val ok = runCatching {
                    BotSessions.setAutoBuyWl(vault, bot.id, enabled.isChecked, vending.text.toString().trim(),
                        amount, drop.text.toString().trim())
                }.getOrDefault(false)
                done(ok)
            }
        })
    }

    private fun chatSpamForm(bot: BotRecord) {
        lateinit var messages: android.widget.EditText
        lateinit var random: Switch
        var intervalMs = bot.chatSpamIntervalMs
        automationForm("Chat Spam", "Save & Start", "Chat Spam started", build = { fields ->
            fields.addView(text("Sends one line per entry, paced by the chat clock plus this floor.", 13f, muted))
            messages = android.widget.EditText(this).apply {
                setText(bot.chatSpamMessages)
                hint = "One message per line"
                setTextColor(this@MainActivity.foreground); setHintTextColor(muted)
                textSize = 14f; minLines = 4; gravity = Gravity.TOP
                setPadding(dp(12), dp(10), dp(12), dp(10))
                background = shape(surface, 10, border)
                inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            }
            fields.addView(messages, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(10) })
            random = switchRow("Random interval (+0–50%)", bot.chatSpamRandom).also { fields.addView(it) }
            sliderField(fields, "Repeat every", 500, 60000, 500, intervalMs, " ms") { intervalMs = it }
        }, saver = { done ->
            val text = messages.text.toString()
            vaultExecutor.execute {
                val saved = runCatching { BotSessions.setChatSpam(vault, bot.id, intervalMs, random.isChecked, text) }.getOrDefault(false)
                val started = saved && runCatching { BotSessions.chatSpamToggle(bot.id, true) }.getOrDefault(false)
                done(started)
            }
        })
    }

    // Bots/List rows show the PC-style parenthesised state; the detail page
    // keeps the full botStatusText. Banned wins over everything.
    private fun botStatusLabel(id: String): String {
        val state = BotSessions.botState(id)
        if (state == 11) return "(BANNED)"
        val status = BotSessions.status(id)
        return when {
            state == 4 || state == 5 || state == 6 || status == 2 -> "(Online)"
            status == 1 || state == 1 || state == 2 || state == 3 || state == 12 || state == 13 -> "(Connecting)"
            else -> "(Offline)"
        }
    }

    private fun botStatusColorForLabel(label: String): Int = when (label) {
        "(BANNED)" -> color("#FF5252")
        "(Offline)" -> color("#E87878")
        "(Online)" -> color("#56C866")
        else -> accent
    }

    private fun botStatusColor(id: String): Int = botStatusColorForLabel(botStatusLabel(id))

    // Drawn status dot for bot rows: filled / half / ring vector by state,
    // tinted with the same colours as the label text beside it.
    private fun applyStatusDot(view: ImageView, label: String) {
        when (label) {
            "(Online)" -> {
                view.setImageResource(R.drawable.ic_dot_filled)
                view.imageTintList = ColorStateList.valueOf(color("#56C866"))
            }
            "(Connecting)" -> {
                view.setImageResource(R.drawable.ic_dot_half)
                view.imageTintList = ColorStateList.valueOf(accent)
            }
            "(BANNED)" -> {
                view.setImageResource(R.drawable.ic_dot_filled)
                view.imageTintList = ColorStateList.valueOf(color("#FF5252"))
            }
            else -> {
                view.setImageResource(R.drawable.ic_dot_ring)
                view.imageTintList = ColorStateList.valueOf(color("#E87878"))
            }
        }
    }

    // Uptime for the Bots-row overview line: "45s" / "12m" / "1h 5m".
    private fun formatUptime(ms: Long): String {
        val totalSeconds = ms / 1000
        val totalMinutes = totalSeconds / 60
        return when {
            totalMinutes >= 60 -> "${totalMinutes / 60}h ${totalMinutes % 60}m"
            totalMinutes >= 1 -> "${totalMinutes}m"
            else -> "${totalSeconds}s"
        }
    }

    // "Online 1h 5m · Ping 38ms · FARM" — each segment present only when the
    // session snapshot has it; "" (line GONE) when offline or no info yet.
    // Missing fields 7-9 (older cached strings) parse as unavailable.
    private fun botOverviewText(id: String): String {
        if (!BotSessions.hasSession(id)) return ""
        val fields = runCatching { BotSessions.botListInfo(id) }.getOrNull()?.split('\t') ?: return ""
        val parts = mutableListOf<String>()
        val uptimeMs = fields.getOrNull(7)?.toLongOrNull() ?: 0L
        if (uptimeMs > 0) parts += "Online ${formatUptime(uptimeMs)}"
        val pingMs = fields.getOrNull(8)?.toLongOrNull() ?: 0L
        if (pingMs > 0) parts += "Ping ${pingMs}ms"
        val world = fields.getOrNull(9)?.trim().orEmpty()
        if (world.isNotEmpty()) parts += world
        return parts.joinToString(" · ")
    }

    private fun botStatusText(id: String): String {
        val status = BotSessions.status(id)
        val base = when (status) {
        1 -> "Connecting..."
        2 -> if (BuildConfig.FULL_BOT_PROBE) {
            val connectionState = when (BotSessions.botState(id)) {
                5 -> "Entering world…"
                6 -> "In world"
                14 -> "Changing server…"
                else -> "Connected"
            }
            val wantsCollect = fleet?.bots?.firstOrNull { it.id == id }?.autoCollect == true
            val collectState = when {
                BotSessions.autoCollectActive(id) -> " · Auto Collect active"
                wantsCollect && !BotSessions.autoCollectEnabled(id) -> " · Auto Collect needs automation access"
                wantsCollect -> " · Auto Collect waiting for world"
                else -> ""
            }
            val farmState = when (BotSessions.farmStatus(id)) {
                1 -> " · Farm request queued"
                2 -> " · Farm queued or running"
                3 -> " · Stopping farm"
                4 -> {
                    val error = BotSessions.farmError(id)
                    if (error == 0) " · Farm ended or was refused" else " · ${BotErrorMessages.describe(error)} ($error)"
                }
                else -> ""
            }
            val state = connectionState + collectState + farmState
            when (val result = BotSessions.warpResult(id)) {
                1 -> "$state · request queued"
                2 -> "$state · world request sent"
                in 101..Int.MAX_VALUE -> "$state · ${BotErrorMessages.describe(result - 100)} (${result - 100})"
                else -> state
            }
        } else "Login accepted · experimental session"
        3 -> if (BuildConfig.FULL_BOT_PROBE && BotSessions.botState(id) == 11) {
            "Account suspended; no automatic retry"
        } else {
            val error = BotSessions.error(id)
            "${BotErrorMessages.describe(error)} ($error)"
        }
        4 -> "Stopped"
        else -> "Offline"
        }
        return base
    }
    private fun farmForm(botId: String) {
        val fields = vertical().apply { setPadding(dp(22), 0, dp(22), dp(10)) }
        fields.addView(text("The bot must be in a world and carry the selected seed. Farm can plant and harvest nearby tiles.", 14f, muted))
        val seed = formField(fields, "Seed item ID", numeric = true, hint = "1–65535")
        val dialog = dialogBuilder("Start Auto Farm").setView(fields).setNegativeButton("Cancel", null)
            .setPositiveButton("Start", null).create()
        dialog.setOnShowListener {
            dialog.getButton(DialogInterface.BUTTON_POSITIVE).setOnClickListener {
                val id = seed.text.toString().toIntOrNull()
                if (id == null || id !in 1..65535) { message("Enter a valid seed item ID"); return@setOnClickListener }
                val gateProblem = automationProblem("Farm", BotSessions.automationGate(botId))
                if (gateProblem != null) { message(gateProblem); return@setOnClickListener }
                if (BotSessions.requestFarm(botId, true, id)) { dialog.dismiss(); message("Farm request queued") }
                else message("Bot must be in a world with no farm request pending")
            }
        }
        dialog.show()
    }
    private fun collectOptionsForm(bot: BotRecord) {
        val fields = vertical().apply { setPadding(dp(22), 0, dp(22), dp(10)) }
        // Slider with a live readout: dragging to a reach is faster and more
        // precise than typing, and the value on screen is always the value
        // that will be saved.
        var rangeTiles = bot.collectRange.coerceIn(1, 25)
        val rangeLabel = text("Pickup reach — $rangeTiles tiles", 13f, foreground, true)
            .apply { setPadding(0, dp(14), 0, dp(4)) }
        fields.addView(rangeLabel)
        val rangeSlider = android.widget.SeekBar(this).apply {
            max = 24
            progress = rangeTiles - 1
            contentDescription = "Pickup reach in tiles"
            setOnSeekBarChangeListener(object : android.widget.SeekBar.OnSeekBarChangeListener {
                override fun onProgressChanged(bar: android.widget.SeekBar?, progress: Int, fromUser: Boolean) {
                    rangeTiles = progress + 1
                    rangeLabel.text = "Pickup reach — $rangeTiles tiles"
                }
                override fun onStartTrackingTouch(bar: android.widget.SeekBar?) {}
                override fun onStopTrackingTouch(bar: android.widget.SeekBar?) {}
            })
        }
        fields.addView(rangeSlider)
        val gems = CheckBox(this).apply { text = "Ignore gems"; setTextColor(this@MainActivity.foreground); isChecked = bot.ignoreGems }
        val essences = CheckBox(this).apply { text = "Ignore essences"; setTextColor(this@MainActivity.foreground); isChecked = bot.ignoreEssences }
        fields.addView(gems); fields.addView(essences)
        val blacklist = formField(fields, "Ignored item IDs", bot.collectBlacklist.joinToString(", "), hint = "Example: 14, 15, 112")
        val scroll = ScrollView(this).apply { isFillViewport = false; addView(fields) }
        val dialog = dialogBuilder("Collect options").setView(scroll).setNegativeButton("Cancel", null)
            .setPositiveButton("Save", null).create()
        dialog.setOnShowListener {
            dialog.getButton(DialogInterface.BUTTON_POSITIVE).setOnClickListener {
                val tiles = rangeTiles.coerceIn(1, 25)
                val ids = try { CollectBlacklist.parse(blacklist.text.toString()) }
                    catch (_: IllegalArgumentException) { message("Use up to 256 item IDs from 1–65535, separated by commas"); return@setOnClickListener }
                val ignoreGems = gems.isChecked; val ignoreEssences = essences.isChecked
                dialog.getButton(DialogInterface.BUTTON_POSITIVE).isEnabled = false
                saving = true
                vaultExecutor.execute {
                    val changed = runCatching { BotSessions.setCollectOptions(vault, bot.id, tiles, ignoreGems, ignoreEssences, ids) }.getOrDefault(false)
                    val updated = runCatching { vault.load() }.getOrNull()
                    runOnUiThread { if (!isDestroyed) {
                        saving = false; if (updated != null) fleet = updated
                        if (changed) dialog.dismiss() else {
                            dialog.getButton(DialogInterface.BUTTON_POSITIVE).isEnabled = true
                            message("Could not apply collect options")
                        }
                        if (selected == 0 || selected == 1) renderPage(false)
                    } }
                }
            }
        }
        dialog.show()
    }
    // Auto Buy Pack: when gems reach the limit the bot buys two World Locks,
    // drops them in the storage world and returns (engine tickAutoBuyPack).
    private fun autoBuyPackForm(bot: BotRecord) {
        val fields = vertical().apply { setPadding(dp(22), 0, dp(22), dp(10)) }
        fields.addView(text("Buys the selected Growtopia Store pack and stores it when this bot's gems reach the limit. One purchase per trip; the full quantity and price must confirm before storage.", 13f, muted))
        val enabled = Switch(this).apply {
            text = "Enable Auto Buy Pack"; setTextColor(this@MainActivity.foreground); textSize = 14f
            minHeight = dp(48); isChecked = bot.autoBuyEnabled
            setPadding(0, dp(10), 0, 0)
        }
        fields.addView(enabled)
        val packOptions = listOf("World Lock ×1 — 2,000 gems", "World Lock ×10 — 20,000 gems", "Signal Jammer — 2,000 gems")
        val packPrices = listOf(2000, 20000, 2000)
        val packSpinner = formSpinner(fields, "Store pack", packOptions, bot.autoBuyPack.coerceIn(0, 2))
        val gems = formField(fields, "Gems limit", bot.autoBuyGemsLimit.toString(), numeric = true,
            hint = "Must be at least the pack price")
        val storage = formField(fields, "Storage world", bot.autoBuyStorageWorld,
            hint = "World name, letters and digits")
        val scroll = ScrollView(this).apply { isFillViewport = false; addView(fields) }
        val dialog = dialogBuilder("Auto Buy Pack").setView(scroll).setNegativeButton("Cancel", null)
            .setPositiveButton("Save", null).create()
        dialog.setOnShowListener {
            dialog.getButton(DialogInterface.BUTTON_POSITIVE).setOnClickListener {
                val limit = gems.text.toString().toIntOrNull()
                if (limit == null || limit < packPrices[packSpinner.selectedItemPosition]) { message("Gems limit must be at least ${packPrices[packSpinner.selectedItemPosition]} for this pack"); return@setOnClickListener }
                val world = storage.text.toString().trim()
                if (world.isEmpty() || world.length > 32 || world.any { it.isWhitespace() }) {
                    message("Enter a storage world name"); return@setOnClickListener
                }
                dialog.getButton(DialogInterface.BUTTON_POSITIVE).isEnabled = false
                saving = true
                vaultExecutor.execute {
                    val changed = runCatching {
                        BotSessions.setAutoBuyPack(vault, bot.id, enabled.isChecked, limit, world, packSpinner.selectedItemPosition)
                    }.getOrDefault(false)
                    val updated = runCatching { vault.load() }.getOrNull()
                    runOnUiThread { if (!isDestroyed) {
                        saving = false; if (updated != null) fleet = updated
                        if (changed) { dialog.dismiss(); message("Auto Buy Pack saved") }
                        else {
                            dialog.getButton(DialogInterface.BUTTON_POSITIVE).isEnabled = true
                            message("Could not apply Auto Buy Pack")
                        }
                        if (selected == 0 || selected == 1) renderPage(false)
                    } }
                }
            }
        }
        dialog.show()
    }
    // Place & Break: block + 5x5 tile picker + modes + pacing sliders, run
    // through the shared preset queue like the desktop card.
    private fun pnbForm(bot: BotRecord) {
        val fields = vertical().apply { setPadding(dp(22), 0, dp(22), dp(10)) }
        fields.addView(text("Places the chosen block on the selected tiles and breaks it again. The bot stands in the middle.", 13f, muted))
        val block = formField(fields, "Block item ID", if (bot.pnbBlockId == 0) "" else bot.pnbBlockId.toString(),
            numeric = true, hint = "Item ID of a foreground block, e.g. 2 for Dirt")
        var mask = bot.pnbMask and 0x1FFFFFF
        fields.addView(text("Tiles", 13f, foreground, true).apply { setPadding(0, dp(14), 0, dp(6)) })
        val grid = android.widget.GridLayout(this).apply { columnCount = 5 }
        val cells = mutableListOf<TextView>()
        fun paint(cell: TextView, bit: Int) {
            val on = bit != 12 && (mask and (1 shl bit)) != 0
            cell.background = shape(if (on) accent else surface, 8, border)
            cell.setTextColor(if (on) (if (light) Color.WHITE else background) else muted)
        }
        for (bit in 0 until 25) {
            val cell = text(if (bit == 12) "•" else "", 14f, muted, true).apply {
                gravity = Gravity.CENTER
                contentDescription = if (bit == 12) "Bot tile" else "Tile $bit"
                if (bit != 12) setOnClickListener {
                    mask = mask xor (1 shl bit)
                    paint(this, bit)
                }
            }
            paint(cell, bit)
            cells.add(cell)
            grid.addView(cell, android.widget.GridLayout.LayoutParams().apply {
                width = dp(44); height = dp(44)
                setMargins(dp(3), dp(3), dp(3), dp(3))
            })
        }
        fields.addView(grid)
        val enablePunch = switchRow("Enable Punch", bot.pnbPunchEnabled).also { fields.addView(it) }
        val enablePlace = switchRow("Enable Place", bot.pnbPlaceEnabled).also { fields.addView(it) }
        fields.addView(text("Punch only = break what stands on the tiles. Place only = fill them and never punch. Both = the classic loop.", 12f, muted))
        fun delaySlider(label: String, initialMs: Int, onValue: (Int) -> Unit): Int {
            val valueLabel = text("$label — ${initialMs} ms", 13f, foreground, true)
                .apply { setPadding(0, dp(12), 0, dp(4)) }
            fields.addView(valueLabel)
            val slider = android.widget.SeekBar(this).apply {
                max = 299
                progress = (initialMs.coerceIn(10, 3000) / 10) - 1
                setOnSeekBarChangeListener(object : android.widget.SeekBar.OnSeekBarChangeListener {
                    override fun onProgressChanged(bar: android.widget.SeekBar?, progress: Int, fromUser: Boolean) {
                        val ms = (progress + 1) * 10
                        valueLabel.text = "$label — $ms ms"
                        onValue(ms)
                    }
                    override fun onStartTrackingTouch(bar: android.widget.SeekBar?) {}
                    override fun onStopTrackingTouch(bar: android.widget.SeekBar?) {}
                })
            }
            fields.addView(slider)
            return initialMs
        }
        var punchDelay = bot.pnbPunchDelayMs
        delaySlider("Break delay", punchDelay) { punchDelay = it }
        var placeDelay = bot.pnbPlaceDelayMs
        delaySlider("Place delay", placeDelay) { placeDelay = it }
        val running = BotSessions.presetRunning(bot.id, "place-break")
        val scroll = ScrollView(this).apply { isFillViewport = false; addView(fields) }
        val dialog = dialogBuilder("Place & Break").setView(scroll).setNegativeButton("Cancel", null)
            .setPositiveButton(if (running) "Stop" else "Start", null).create()
        dialog.setOnShowListener {
            dialog.getButton(DialogInterface.BUTTON_POSITIVE).setOnClickListener {
                if (running) {
                    dialog.dismiss()
                    vaultExecutor.execute {
                        val stopped = runCatching { BotSessions.stopPreset(bot.id, "place-break") }.getOrDefault(false)
                        runOnUiThread { if (!isDestroyed) {
                            message(if (stopped) "Place & Break stopped" else "Could not stop Place & Break")
                            if (selected == 0 || selected == 1) renderPage(false)
                        } }
                    }
                    return@setOnClickListener
                }
                val blockId = block.text.toString().toIntOrNull()
                if (blockId == null || blockId !in 1..65535) { message("Enter a block item ID"); return@setOnClickListener }
                if (mask == 0) { message("Pick at least one tile"); return@setOnClickListener }
                if (!enablePunch.isChecked && !enablePlace.isChecked) { message("Enable Punch, Place, or both"); return@setOnClickListener }
                dialog.getButton(DialogInterface.BUTTON_POSITIVE).isEnabled = false
                saving = true
                vaultExecutor.execute {
                    val saved = runCatching {
                        BotSessions.setPlaceBreak(vault, bot.id, blockId, mask, enablePunch.isChecked, enablePlace.isChecked, punchDelay, placeDelay)
                    }.getOrDefault(false)
                    val gateProblem = automationProblem("Place & Break", runCatching { BotSessions.automationGate(bot.id) }.getOrDefault(1))
                    val started = gateProblem == null && saved && runCatching { BotSessions.runPreset(bot.id, "place-break") }.getOrDefault(false)
                    val updated = runCatching { vault.load() }.getOrNull()
                    runOnUiThread { if (!isDestroyed) {
                        saving = false; if (updated != null) fleet = updated
                        if (started) { dialog.dismiss(); message("Place & Break started") }
                        else {
                            dialog.getButton(DialogInterface.BUTTON_POSITIVE).isEnabled = true
                            message(gateProblem ?: "Could not start Place & Break; connect the bot and check its bag")
                        }
                        if (selected == 0 || selected == 1) renderPage(false)
                    } }
                }
            }
        }
        dialog.show()
    }
    private fun setAutoCollect(botId: String, enabled: Boolean) {
        if (saving) return
        saving = true
        vaultExecutor.execute {
            val changed = runCatching { BotSessions.setAutoCollect(vault, botId, enabled) }.getOrDefault(false)
            val updated = runCatching { vault.load() }.getOrNull()
            runOnUiThread { if (!isDestroyed) {
                saving = false; if (updated != null) fleet = updated
                if (!changed) message("Could not change Auto Collect; check automation access")
                if (selected == 0 || selected == 1) renderPage(false)
            } }
        }
    }
    private fun worldForm(botId: String) {
        val fields = vertical().apply { setPadding(dp(22), 0, dp(22), dp(10)) }
        val world = formField(fields, "World name", hint = "World or world:door")
        val dialog = dialogBuilder("Enter world").setView(fields).setNegativeButton("Cancel", null)
            .setPositiveButton("Enter", null).create()
        dialog.setOnShowListener {
            dialog.getButton(DialogInterface.BUTTON_POSITIVE).setOnClickListener {
                val name = world.text.toString().trim().uppercase(java.util.Locale.ROOT)
                if (BotSessions.requestWarp(botId, name)) {
                    dialog.dismiss(); message("World request queued")
                } else message("Check the world name and bot connection")
            }
        }
        dialog.show()
    }
    // Our own toast: a themed pill pinned to the bottom of the activity
    // window, so feedback looks like Zephyr instead of android.widget.Toast.
    private var toastView: TextView? = null
    private val toastHandler = Handler(Looper.getMainLooper())
    private fun message(text: String) {
        val root = window.decorView as? ViewGroup ?: return
        root.post {
            if (isDestroyed) return@post
            toastHandler.removeCallbacksAndMessages(null)
            toastView?.let { (it.parent as? ViewGroup)?.removeView(it) }
            toastView = null
            val pill = text(text, 14f, foreground, true).apply {
                background = shape(surface, 22, border)
                setPadding(dp(18), dp(10), dp(18), dp(10))
                gravity = Gravity.CENTER
                elevation = dp(6).toFloat()
            }
            toastView = pill
            root.addView(pill, FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL).apply {
                bottomMargin = dp(30); leftMargin = dp(24); rightMargin = dp(24)
            })
            pill.alpha = 0f; pill.translationY = dp(8).toFloat()
            pill.animate().alpha(1f).translationY(0f).setDuration(160).start()
            toastHandler.postDelayed({
                pill.animate().alpha(0f).translationY(dp(6).toFloat()).setDuration(180)
                    .withEndAction {
                        (pill.parent as? ViewGroup)?.removeView(pill)
                        if (toastView === pill) toastView = null
                    }
            }, 2600)
        }
    }
    private fun startBot(id: String) {
        if (LicenseRuntime.state !is LicenseResult.Available) { message("Activate your license in Settings first"); return }
        if (android.os.Build.VERSION.SDK_INT >= 33 &&
            checkSelfPermission(android.Manifest.permission.POST_NOTIFICATIONS) != android.content.pm.PackageManager.PERMISSION_GRANTED) {
            if (pendingNotificationBot != null) return
            pendingNotificationBot = id
            requestPermissions(arrayOf(android.Manifest.permission.POST_NOTIFICATIONS), 4101)
            return
        }
        startBotWithService(id)
    }
    // Bulk proxy .txt import (SAF picker): fills the form's text field on
    // the worker, then the form's own Import button parses and saves.
    @Deprecated("Android file picker callback")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode != 4102 || resultCode != RESULT_OK) return
        val uri = data?.data ?: return
        vaultExecutor.execute {
            val text = runCatching {
                contentResolver.openInputStream(uri)?.bufferedReader(Charsets.UTF_8)?.use { it.readText() }
            }.getOrNull()
            runOnUiThread {
                if (!isDestroyed) {
                    val field = bulkProxyField
                    if (field != null && text != null) {
                        field.setText(text.take(1_000_000))
                        field.setSelection(field.text.length)
                    } else message("Could not read that file")
                }
            }
        }
    }
    @Deprecated("Android permission callback")
    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults)
        if (requestCode == 4101) {
            val id = pendingNotificationBot
            pendingNotificationBot = null
            if (grantResults.firstOrNull() != android.content.pm.PackageManager.PERMISSION_GRANTED)
                message("Notifications are off; Android still shows running services in its task manager")
            if (id != null) startBotWithService(id)
        }
    }
    private fun startBotWithService(id: String) {
        if (saving || LicenseRuntime.state !is LicenseResult.Available) return
        val ready = BotServiceController.prepare(applicationContext)
        saving = true; renderPage(false)
        vaultExecutor.execute {
            var serviceReady = false
            val result = try {
                serviceReady = ready.get(8, java.util.concurrent.TimeUnit.SECONDS)
                if (serviceReady) runCatching { BotSessions.start(vault, id) } else Result.success(false)
            } catch (_: Exception) { Result.success(false) }
            finally { BotServiceController.release(ready) }
            val updated = runCatching { vault.load() }.getOrNull()
            runOnUiThread {
                if (!isDestroyed) {
                    saving = false; if (updated != null) fleet = updated
                    if (!result.getOrDefault(false)) message(if (serviceReady) "Could not start bot; check the license and account" else "Could not start the bot background service")
                    if (selected == 0 || selected == 1) renderPage(false)
                }
            }
        }
    }
    private fun stopBot(id: String) {
        saving = true; renderPage(false)
        vaultExecutor.execute {
            val stopped = runCatching { BotSessions.stop(vault, id) }
            val updated = runCatching { vault.load() }.getOrNull()
            runOnUiThread { if (!isDestroyed) {
                saving = false; if (updated != null) fleet = updated
                if (stopped.isFailure) message("Could not stop the bot cleanly")
                else if (!stopped.getOrDefault(false)) message("Stopped, but the refreshed token could not be saved")
                if (selected == 0 || selected == 1) renderPage(false)
            } }
        }
    }
    // -----------------------------------------------------------------------
    // WorldView (desktop WorldCanvas parity): the engine snapshot gives the
    // exact sprite rects the PC canvas draws; here we decode the same
    // tiles_page*.rttex atlases (bundled in APK assets, like the desktop's
    // embedded fallback), pre-render the world into one bitmap, and draw
    // player names + signs over it with pan/zoom and tap-to-inspect.
    // -----------------------------------------------------------------------
    data class WorldPlayerLabel(val name: String, val x: Int, val y: Int, val color: Int, val netId: Int = 0)
    data class WorldSignLabel(val x: Int, val y: Int, val text: String)

    private inner class AtlasCache {
        private val cache = mutableMapOf<String, Bitmap>()
        fun page(name: String): Bitmap? {
            cache[name]?.let { return it }
            val bitmap = decodeRttex(name) ?: return null
            cache[name] = bitmap
            return bitmap
        }
        private fun decodeRttex(name: String): Bitmap? = try {
            val bytes = assets.open("tiles/$name").use { it.readBytes() }
            fun u32(data: ByteArray, off: Int): Int =
                (data[off].toInt() and 0xFF) or ((data[off + 1].toInt() and 0xFF) shl 8) or
                    ((data[off + 2].toInt() and 0xFF) shl 16) or ((data[off + 3].toInt() and 0xFF) shl 24)
            if (bytes.size < 124 || String(bytes, 0, 6, Charsets.US_ASCII) != "RTPACK") null
            else {
                val raw = java.util.zip.InflaterInputStream(
                    java.io.ByteArrayInputStream(bytes, 32, bytes.size - 32)).use { it.readBytes() }
                if (raw.size < 124 || String(raw, 0, 6, Charsets.US_ASCII) != "RTTXTR") null
                else {
                    val w = u32(raw, 8); val h = u32(raw, 12)
                    if (w <= 0 || h <= 0 || u32(raw, 16) != 5121 || raw.size < 124 + w * h * 4) null
                    else {
                        val pixels = IntArray(w * h)
                        for (row in 0 until h) {
                            var dst = row * w
                            var src = 124 + (h - 1 - row) * w * 4
                            for (x in 0 until w) {
                                val r = raw[src].toInt() and 0xFF
                                val g = raw[src + 1].toInt() and 0xFF
                                val b = raw[src + 2].toInt() and 0xFF
                                val a = raw[src + 3].toInt() and 0xFF
                                pixels[dst++] = (a shl 24) or (r shl 16) or (g shl 8) or b
                                src += 4
                            }
                        }
                        Bitmap.createBitmap(pixels, w, h, Bitmap.Config.ARGB_8888)
                    }
                }
            }
        } catch (_: Exception) { null } catch (_: OutOfMemoryError) { null }
    }

    inner class WorldCanvasView(context: Context) : View(context) {
        var worldBitmap: Bitmap? = null
        var worldTilesW = 0
        var worldTilesH = 0
        var players: List<WorldPlayerLabel> = emptyList()
        var signs: List<WorldSignLabel> = emptyList()
        var onTileTap: ((Int, Int) -> Unit)? = null
        var onTileDoubleTap: ((Int, Int) -> Unit)? = null
        var onTileLongPress: ((Int, Int) -> Unit)? = null
        // Set when this press already fired a long-press, so the release does
        // not also land as a tap-inspect on the same tile.
        private var longPressHandled = false
        private var scaleF = 0f
        private var panX = 0f
        private var panY = 0f
        private var fitted = false
        private val drawPaint = Paint().apply { isFilterBitmap = false }
        private val labelPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            textAlign = Paint.Align.CENTER; typeface = Typeface.DEFAULT_BOLD
        }
        private val shadowPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            textAlign = Paint.Align.CENTER; typeface = Typeface.DEFAULT_BOLD; color = Color.BLACK
        }
        private val markerPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.FILL }
        private val outlinePaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
            style = Paint.Style.STROKE; strokeWidth = 2f
        }
        private val scaleDetector = ScaleGestureDetector(context, object : ScaleGestureDetector.SimpleOnScaleGestureListener() {
            override fun onScale(detector: ScaleGestureDetector): Boolean {
                val old = scaleF
                if (old <= 0f) return false
                scaleF = (scaleF * detector.scaleFactor).coerceIn(2f, 72f)
                val applied = scaleF / old
                panX = detector.focusX - (detector.focusX - panX) * applied
                panY = detector.focusY - (detector.focusY - panY) * applied
                invalidate()
                return true
            }
        })
        private val tapDetector = GestureDetector(context, object : GestureDetector.SimpleOnGestureListener() {
            private fun tileAt(e: MotionEvent): Pair<Int, Int>? {
                if (scaleF <= 0f) return null
                val tx = ((e.x - panX) / scaleF).toInt()
                val ty = ((e.y - panY) / scaleF).toInt()
                return if (tx in 0 until worldTilesW && ty in 0 until worldTilesH) tx to ty else null
            }
            override fun onDown(e: MotionEvent): Boolean {
                longPressHandled = false
                return true
            }
            override fun onLongPress(e: MotionEvent) {
                val (tx, ty) = tileAt(e) ?: return
                longPressHandled = true
                onTileLongPress?.invoke(tx, ty)
            }
            override fun onSingleTapUp(e: MotionEvent): Boolean {
                if (longPressHandled) return false
                val (tx, ty) = tileAt(e) ?: return false
                onTileTap?.invoke(tx, ty)
                return true
            }
            override fun onDoubleTap(e: MotionEvent): Boolean {
                val (tx, ty) = tileAt(e) ?: return false
                onTileDoubleTap?.invoke(tx, ty)
                return true
            }
        })
        private var lastTouchX = 0f
        private var lastTouchY = 0f
        private var touching = false

        init {
            isClickable = true
            setBackgroundColor(color("#0B0C0F"))
        }

        fun fitToView() {
            fitted = false
            if (width > 0 && height > 0 && worldTilesW > 0 && worldTilesH > 0) applyFit()
            invalidate()
        }

        private fun applyFit() {
            scaleF = minOf(width.toFloat() / worldTilesW, height.toFloat() / worldTilesH)
            panX = (width - worldTilesW * scaleF) / 2f
            panY = (height - worldTilesH * scaleF) / 2f
            fitted = true
        }

        override fun onSizeChanged(w: Int, h: Int, ow: Int, oh: Int) {
            super.onSizeChanged(w, h, ow, oh)
            if (!fitted && worldTilesW > 0 && w > 0 && h > 0) applyFit()
        }

        override fun onTouchEvent(event: MotionEvent): Boolean {
            scaleDetector.onTouchEvent(event)
            tapDetector.onTouchEvent(event)
            when (event.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    lastTouchX = event.x; lastTouchY = event.y; touching = true
                    parent?.requestDisallowInterceptTouchEvent(true)
                }
                MotionEvent.ACTION_MOVE -> {
                    if (event.pointerCount == 1 && touching && !scaleDetector.isInProgress) {
                        panX += event.x - lastTouchX
                        panY += event.y - lastTouchY
                        invalidate()
                    }
                    lastTouchX = event.x; lastTouchY = event.y
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    touching = false
                    parent?.requestDisallowInterceptTouchEvent(false)
                }
            }
            return true
        }

        override fun onDraw(canvas: Canvas) {
            super.onDraw(canvas)
            val bmp = worldBitmap ?: return
            if (scaleF <= 0f || worldTilesW <= 0) return
            canvas.drawBitmap(bmp, null,
                RectF(panX, panY, panX + worldTilesW * scaleF, panY + worldTilesH * scaleF), drawPaint)
            if (scaleF >= 20f) {
                labelPaint.textSize = scaleF * 0.42f
                labelPaint.color = Color.rgb(25, 25, 25)
                for (sign in signs) {
                    canvas.drawText(sign.text, panX + (sign.x + 0.5f) * scaleF,
                        panY + (sign.y + 0.62f) * scaleF, labelPaint)
                }
            }
            // Names are always drawn (characters are not rendered, like the
            // desktop): a marker dot on the player's tile plus their name
            // above it, so bots/others are identifiable even zoomed out to
            // a whole-world fit where a tile is only a few pixels wide.
            val fontPx = (scaleF * 0.52f).coerceIn(11f, 22f)
            labelPaint.textSize = fontPx
            shadowPaint.textSize = fontPx
            for (player in players) {
                val isLocal = player.color == 1
                val ink = when (player.color) {
                    1 -> this@MainActivity.accent
                    2 -> this@MainActivity.color("#56C866")
                    3 -> this@MainActivity.color("#A0EAA0")
                    else -> this@MainActivity.foreground
                }
                val tileLeft = panX + player.x * scaleF
                val tileTop = panY + player.y * scaleF
                if (isLocal) {
                    outlinePaint.color = ink
                    canvas.drawRect(tileLeft, tileTop, tileLeft + scaleF, tileTop + scaleF, outlinePaint)
                }
                val cx = panX + (player.x + 0.5f) * scaleF
                val cy = panY + player.y * scaleF - 3f
                val radius = (scaleF * 0.2f).coerceIn(2.5f, 6f)
                markerPaint.color = Color.BLACK
                canvas.drawCircle(cx, tileTop + scaleF * 0.5f, radius + 1.5f, markerPaint)
                markerPaint.color = ink
                canvas.drawCircle(cx, tileTop + scaleF * 0.5f, radius, markerPaint)
                labelPaint.color = ink
                canvas.drawText(player.name, cx + 1f, cy + 1f, shadowPaint)
                canvas.drawText(player.name, cx, cy, labelPaint)
            }
        }
    }

    private fun buildWorldBitmap(commands: IntArray, pages: List<String>, cache: AtlasCache): Bitmap? {
        if (commands.size < 5 || commands[0] != 1) return null
        val w = commands[1]; val h = commands[2]
        val tileCmds = commands[3]; val dropCmds = commands[4]
        if (w <= 0 || h <= 0 || tileCmds < 0 || dropCmds < 0) return null
        if (commands.size < 5 + tileCmds * 8 + dropCmds * 6) return null
        val bitmaps = pages.map { cache.page(it) }
        return try {
            val bmp = Bitmap.createBitmap(w * 32, h * 32, Bitmap.Config.ARGB_8888)
            val canvas = Canvas(bmp)
            val plain = Paint().apply { isFilterBitmap = false }
            val tintPaints = mutableMapOf<Int, Paint>()
            fun tintPaint(r: Int, g: Int, b: Int): Paint {
                val key = (r shl 16) or (g shl 8) or b
                return tintPaints.getOrPut(key) {
                    Paint().apply {
                        isFilterBitmap = false
                        colorFilter = ColorMatrixColorFilter(ColorMatrix(floatArrayOf(
                            r / 255f, 0f, 0f, 0f, 0f,
                            0f, g / 255f, 0f, 0f, 0f,
                            0f, 0f, b / 255f, 0f, 0f,
                            0f, 0f, 0f, 1f, 0f)))
                    }
                }
            }
            var i = 5
            repeat(tileCmds) {
                val idx = commands[i]; val page = commands[i + 1]
                val sx = commands[i + 2]; val sy = commands[i + 3]
                val flip = commands[i + 4]
                val tr = commands[i + 5]; val tg = commands[i + 6]; val tb = commands[i + 7]
                i += 8
                val src = bitmaps.getOrNull(page) ?: return@repeat
                val tx = idx % w; val ty = idx / w
                val dest = Rect(tx * 32, ty * 32, tx * 32 + 32, ty * 32 + 32)
                val paint = if (tr == 255 && tg == 255 && tb == 255) plain else tintPaint(tr, tg, tb)
                val srcRect = Rect(sx, sy, sx + 32, sy + 32)
                if (flip == 1) {
                    canvas.save()
                    canvas.translate((tx * 32 + 32).toFloat(), 0f)
                    canvas.scale(-1f, 1f)
                    canvas.drawBitmap(src, srcRect, dest, paint)
                    canvas.restore()
                } else {
                    canvas.drawBitmap(src, srcRect, dest, paint)
                }
            }
            repeat(dropCmds) {
                val page = commands[i]; val sx = commands[i + 1]; val sy = commands[i + 2]
                val px = commands[i + 3]; val py = commands[i + 4]; val size = commands[i + 5]
                i += 6
                val src = bitmaps.getOrNull(page) ?: return@repeat
                val centerX = px / 64f * 32f
                val centerY = py / 64f * 32f
                val half = size / 64f * 16f
                canvas.drawBitmap(src, Rect(sx, sy, sx + 32, sy + 32),
                    RectF(centerX - half, centerY - half, centerX + half, centerY + half), plain)
            }
            bmp
        } catch (_: Exception) { null } catch (_: OutOfMemoryError) { null }
    }

    private var worldBotId: String? = null
    private var lastLocalTile: Pair<Int, Int>? = null
    private var moveRepeat: Runnable? = null
    // Growtopia-style control overlay state (world page).
    private var worldOverlayHost: FrameLayout? = null
    private var facingDx = 1
    private var worldTool = 0 // 0 = fist, 1 = wrench
    private var lastTappedTile: Pair<Int, Int>? = null
    private var lastWorldPlayers: List<WorldPlayerLabel> = emptyList()
    private val hotbarSlotViews = mutableListOf<View>()
    // Real Growtopia tool sprites (fist 18 / wrench 32): rect strings fetched
    // once per bot, cropped icons cached by item id (built off the UI thread
    // in worldTick), views applied idempotently on every worldPage build.
    private val hotbarIconViews = mutableMapOf<Int, ImageView>()
    private val hotbarFallbackViews = mutableMapOf<Int, TextView>()
    private var actionIconView: ImageView? = null
    private var actionFallbackView: ImageView? = null
    private var fistSpriteRect: String? = null
    private var wrenchSpriteRect: String? = null
    private val itemIconBitmaps = mutableMapOf<Int, Bitmap>()
    // Server dialog overlay state. dismissedDialogSeq remembers a dialog the
    // user closed locally so the next poll does not rebuild it under them.
    private var shownDialogSeq = 0L
    private var dismissedDialogSeq = 0L
    private var dialogOverlay: View? = null
    private var currentDialog: ServerDialog? = null
    // Inventory section state (desktop parity: one persistent amount per
    // device, selected stack survives re-renders while the item is carried).
    private var invQuantity = 200
    private var selectedInvId: Int? = null
    private var invStatusText: String? = null
    private var invExpanded = false
    private data class InvEntry(val id: Int, val count: Int, val clothingType: Int, val wearable: Boolean, val name: String)
    private var worldCanvas: WorldCanvasView? = null
    private var worldNameView: TextView? = null
    private var worldInfoView: TextView? = null
    private var lastWorldCommands: IntArray? = null
    private var lastWorldPlayersText: String? = null
    private var lastWorldSignsText: String? = null
    private var lastWorldNameText: String? = null
    private var currentWorldSigns: List<WorldSignLabel> = emptyList()
    private val worldAtlasCache = AtlasCache()
    private val worldTick: Runnable = object : Runnable {
        override fun run() {
            if (selected != 4 || detailBotId != null) return
            val botId = worldBotId ?: return
            vaultExecutor.execute {
                val commands = runCatching { BotSessions.worldCommands(botId) }.getOrNull() ?: IntArray(0)
                val pages = runCatching { BotSessions.worldPages(botId) }.getOrDefault(emptyList())
                val playersText = runCatching { BotSessions.worldPlayers(botId) }.getOrNull()
                val signsText = runCatching { BotSessions.worldSigns(botId) }.getOrNull()
                val name = runCatching { BotSessions.worldName(botId) }.getOrNull()
                val dialogText = runCatching { BotSessions.worldDialog(botId) }.getOrNull()
                // Real fist/wrench sprites: fetch each rect once per bot
                // (a null stays retryable next tick), crop here off the UI
                // thread; applyItemIcons on the UI thread shows them.
                if (fistSpriteRect == null) fistSpriteRect = runCatching { BotSessions.itemSprite(botId, 18) }.getOrNull()
                if (wrenchSpriteRect == null) wrenchSpriteRect = runCatching { BotSessions.itemSprite(botId, 32) }.getOrNull()
                itemIconBitmap(18); itemIconBitmap(32)
                val last = lastWorldCommands
                val changed = last == null || !last.contentEquals(commands)
                val bitmap = if (changed && commands.isNotEmpty()) buildWorldBitmap(commands, pages, worldAtlasCache) else null
                runOnUiThread {
                    if (!isDestroyed && selected == 4 && detailBotId == null) {
                        if (changed) lastWorldCommands = commands
                        val canvas = worldCanvas
                        if (canvas != null) {
                            if (bitmap != null && commands.size >= 3) {
                                val newW = commands[1]; val newH = commands[2]
                                val dimsChanged = canvas.worldTilesW != newW || canvas.worldTilesH != newH
                                canvas.worldBitmap?.recycle()
                                canvas.worldBitmap = bitmap
                                canvas.worldTilesW = newW; canvas.worldTilesH = newH
                                if (dimsChanged) canvas.fitToView()
                            } else if (changed && commands.isEmpty()) {
                                canvas.worldBitmap?.recycle()
                                canvas.worldBitmap = null; canvas.worldTilesW = 0; canvas.worldTilesH = 0
                            }
                            if (playersText != lastWorldPlayersText) {
                                lastWorldPlayersText = playersText
                                canvas.players = playersText?.lines()?.mapNotNull { line ->
                                    val f = line.split('\t')
                                    if (f.size >= 4) WorldPlayerLabel(f[0], f[1].toIntOrNull() ?: 0,
                                        f[2].toIntOrNull() ?: 0, f[3].toIntOrNull() ?: 0,
                                        f.getOrNull(4)?.toIntOrNull() ?: 0) else null
                                } ?: emptyList()
                                lastWorldPlayers = canvas.players
                                canvas.players.firstOrNull { it.color == 1 }?.let { lastLocalTile = it.x to it.y }
                            }
                            if (signsText != lastWorldSignsText) {
                                lastWorldSignsText = signsText
                                currentWorldSigns = signsText?.lines()?.mapNotNull { line ->
                                    val f = line.split('\t', limit = 3)
                                    if (f.size >= 3) WorldSignLabel(f[0].toIntOrNull() ?: 0,
                                        f[1].toIntOrNull() ?: 0, f[2]) else null
                                } ?: emptyList()
                                canvas.signs = currentWorldSigns
                            }
                            canvas.invalidate()
                        }
                        val shownName = when {
                            name != null && name.isNotEmpty() -> name
                            commands.isNotEmpty() -> "World"
                            else -> "Waiting for world…"
                        }
                        if (shownName != lastWorldNameText) {
                            lastWorldNameText = shownName
                            worldNameView?.text = shownName
                        }
                        handleWorldDialog(dialogText)
                        applyItemIcons()
                        statusHandler.postDelayed(worldTick, 1500)
                    }
                }
            }
        }
    }

    // Double-tap pathfind + manual move buttons. Both go through the
    // session worker (Bot.walkPath remembers the target and steps once per
    // tick, cancelling automation like a desktop click-walk does).
    private fun requestPathfind(tx: Int, ty: Int) {
        val botId = worldBotId ?: return
        worldInfoView?.text = "Walking to ($tx, $ty)…"
        vaultExecutor.execute {
            val ok = runCatching { BotSessions.requestWalkPath(botId, tx, ty) }.getOrDefault(false)
            runOnUiThread {
                if (!isDestroyed && !ok) {
                    worldInfoView?.text = "Could not walk there — connect the bot and enter a world first"
                }
            }
        }
    }

    private fun stepToward(dx: Int, dy: Int) {
        if (dx != 0) facingDx = if (dx > 0) 1 else -1
        val (lx, ly) = lastLocalTile ?: run {
            worldInfoView?.text = "Bot position unknown yet — wait for the world snapshot."
            return
        }
        val tx = lx + dx; val ty = ly + dy
        lastLocalTile = tx to ty
        requestPathfind(tx, ty)
    }

    private fun stopMoveRepeat() {
        moveRepeat?.let { statusHandler.removeCallbacks(it) }
        moveRepeat = null
    }

    private fun startMoveRepeat(dx: Int, dy: Int) {
        stopMoveRepeat()
        val repeat = object : Runnable {
            override fun run() {
                stepToward(dx, dy)
                statusHandler.postDelayed(this, 230)
            }
        }
        moveRepeat = repeat
        statusHandler.postDelayed(repeat, 230)
    }

    // The real reason an automation start would be refused, or null when it
    // may proceed. Replaces the old generic "connect the bot" message that
    // also fired for edition/busy refusals on an already-connected bot.
    private fun automationProblem(label: String, gate: Int): String? {
        val edition = BotSessions.licenseEdition().replaceFirstChar { it.uppercase() }
        return when (gate) {
            0 -> null
            2 -> "License is not active — activate it in Settings first"
            3 -> "$label needs a Pro license (current: ${edition.ifEmpty { "Free" }})"
            4 -> "$label could not start — another automation is already running. Stop it first."
            else -> "Connect the bot first"
        }
    }

    // Drop/trash/wear/refresh-bag run on the session worker (queued in
    // FullBotSession, like farm/warp). Polls the consumed result code here
    // so the section can report the wire's answer instead of guessing.
    private fun queueInvAction(botId: String, kind: Int, itemId: Int, count: Int, slot: Int, successText: String) {
        invStatusText = "Working…"
        renderPage(false)
        vaultExecutor.execute {
            val queued = runCatching { BotSessions.requestInvAction(botId, kind, itemId, count, slot) }.getOrDefault(false)
            if (!queued) {
                runOnUiThread { if (!isDestroyed) { invStatusText = "Could not queue that action — connect the bot first"; renderPage(false) } }
                return@execute
            }
            var result = -2
            var spins = 0
            while ((result == -2 || result == -1) && spins < 40) {
                Thread.sleep(200)
                result = runCatching { BotSessions.invActionResult(botId) }.getOrDefault(-1)
                spins++
            }
            val finalResult = result
            runOnUiThread {
                if (!isDestroyed) {
                    invStatusText = when {
                        finalResult == 0 -> successText
                        finalResult == -2 || finalResult == -1 -> "Action still pending — tap Refresh in a moment"
                        else -> BotErrorMessages.describe(finalResult) + " ($finalResult)"
                    }
                    renderPage(false)
                }
            }
        }
    }

    private fun showTileInfo(tx: Int, ty: Int) {
        val botId = worldBotId ?: return
        worldInfoView?.text = "Tile ($tx, $ty) — loading…"
        vaultExecutor.execute {
            val tile = runCatching { BotSessions.worldTile(botId, tx, ty) }.getOrNull()
            val fg = tile?.getOrNull(0) ?: 0
            val bg = tile?.getOrNull(1) ?: 0
            val fgName = if (fg > 0) runCatching { BotSessions.itemName(botId, fg) }.getOrDefault("") else ""
            val bgName = if (bg > 0) runCatching { BotSessions.itemName(botId, bg) }.getOrDefault("") else ""
            val sign = currentWorldSigns.firstOrNull { it.x == tx && it.y == ty }
            runOnUiThread {
                if (!isDestroyed) {
                    val info = worldInfoView ?: return@runOnUiThread
                    if (tile == null) {
                        info.text = "Tile ($tx, $ty) — no data (bot left the world?)"
                    } else {
                        val lines = mutableListOf("Tile ($tx, $ty)")
                        lines += if (fg > 0) "Foreground: ${fgName.ifEmpty { "item" }} ($fg)" else "Foreground: —"
                        lines += if (bg > 0) "Background: ${bgName.ifEmpty { "item" }} ($bg)" else "Background: —"
                        val flags = mutableListOf<String>()
                        if (tile.getOrNull(2) == 1) flags += "flipped"
                        if (tile.getOrNull(3) == 1) flags += "seedling"
                        if (flags.isNotEmpty()) lines += flags.joinToString(" · ")
                        if (sign != null) lines += "Sign: ${sign.text}"
                        info.text = lines.joinToString("\n")
                    }
                }
            }
        }
    }

    // ---- Server dialog model (BotSessions.worldDialog wire format) ----
    private class DlgInput(val callback: String, val placeholder: String, val value: String,
                           val maxLength: Int, val password: Boolean, val playerPicker: Boolean) {
        var edit: EditText? = null
    }
    private class DlgCheck(val callback: String, val label: String, val checked: Boolean) {
        var box: CheckBox? = null
    }
    private data class DlgButton(val id: String, val label: String, val legacy: Boolean,
                                 val footer: Boolean, val large: Boolean)
    private data class DlgRawRow(val kind: Int, val index: Int, val large: Boolean, val text: String)
    private data class DlgRow(val kind: Int, val large: Boolean, val text: String,
                              val inputIndex: Int = -1, val checkIndex: Int = -1, val buttonIndex: Int = -1)
    private data class ServerDialog(val sequence: Long, val name: String, val title: String,
                                    val quickExit: Int, val embeds: List<Pair<String, String>>,
                                    val rows: List<DlgRow>, val text: String, val cancelLabel: String,
                                    val buttons: List<DlgButton>, val inputs: List<DlgInput>,
                                    val checks: List<DlgCheck>)

    // The native dialog format escapes \, tab and newline in text fields; the
    // fields arrive tab-separated, so unescape after splitting.
    private fun unescapeDialogField(value: String): String {
        val out = StringBuilder(value.length)
        var i = 0
        while (i < value.length) {
            val c = value[i]
            if (c == '\\' && i + 1 < value.length) {
                when (value[i + 1]) {
                    '\\' -> out.append('\\')
                    't' -> out.append('\t')
                    'n' -> out.append('\n')
                    else -> { out.append(c); out.append(value[i + 1]) }
                }
                i += 2
            } else {
                out.append(c); i++
            }
        }
        return out.toString()
    }

    private fun parseWorldDialog(raw: String): ServerDialog? {
        var sequence = 0L
        var name = ""; var title = ""; var quickExit = 0
        val embeds = mutableListOf<Pair<String, String>>()
        val rawRows = mutableListOf<DlgRawRow>()
        val txtTexts = mutableListOf<String>(); val txtDisplays = mutableListOf<String>()
        var cancelLabel = ""
        val buttons = mutableListOf<DlgButton>()
        val inputs = mutableListOf<DlgInput>()
        val checks = mutableListOf<DlgCheck>()
        for (line in raw.lines()) {
            if (line.isEmpty()) continue
            val parts = line.split('\t').map { unescapeDialogField(it) }
            fun f(i: Int): String = parts.getOrElse(i) { "" }
            when (parts[0]) {
                "META" -> { sequence = f(1).toLongOrNull() ?: 0L; name = f(2); title = f(3); quickExit = f(4).toIntOrNull() ?: 0 }
                "EMB" -> embeds += f(1) to f(2)
                "ROW" -> rawRows += DlgRawRow(f(1).toIntOrNull() ?: 0, f(2).toIntOrNull() ?: 0,
                    f(4).toIntOrNull() == 1, f(5))
                "TXT" -> { txtTexts += f(1); txtDisplays += f(2) }
                "CANCEL" -> cancelLabel = f(1)
                "BTN" -> buttons += DlgButton(f(1), f(2), f(3).toIntOrNull() == 1,
                    f(4).toIntOrNull() == 1, f(5).toIntOrNull() == 1)
                "INP" -> inputs += DlgInput(f(1), f(2), f(3), f(4).toIntOrNull() ?: 0,
                    f(5).toIntOrNull() == 1, f(6).toIntOrNull() == 1)
                "CHK" -> checks += DlgCheck(f(1), f(2), f(3).toIntOrNull() == 1)
            }
        }
        if (sequence == 0L) return null
        // Resolve each ROW to its input/check/button. The row index is the
        // ordinal of that kind; fall back to the next unused entry so a row
        // still gets a widget if the index does not line up.
        val usedInputs = mutableSetOf<Int>(); val usedChecks = mutableSetOf<Int>(); val usedButtons = mutableSetOf<Int>()
        fun pickInput(index: Int): Int {
            if (index in inputs.indices && usedInputs.add(index)) return index
            val next = inputs.indices.firstOrNull { it !in usedInputs } ?: return -1
            usedInputs.add(next); return next
        }
        fun pickCheck(index: Int): Int {
            if (index in checks.indices && usedChecks.add(index)) return index
            val next = checks.indices.firstOrNull { it !in usedChecks } ?: return -1
            usedChecks.add(next); return next
        }
        fun pickButton(index: Int): Int {
            if (index in buttons.indices && usedButtons.add(index)) return index
            val next = buttons.indices.firstOrNull { it !in usedButtons } ?: return -1
            usedButtons.add(next); return next
        }
        val rows = rawRows.map { row ->
            when (row.kind) {
                2 -> DlgRow(row.kind, row.large, row.text, inputIndex = pickInput(row.index))
                3 -> DlgRow(row.kind, row.large, row.text, checkIndex = pickCheck(row.index))
                4 -> DlgRow(row.kind, row.large, row.text, buttonIndex = pickButton(row.index))
                else -> DlgRow(row.kind, row.large, row.text)
            }
        }
        val text = txtTexts.firstOrNull { it.isNotEmpty() } ?: txtDisplays.firstOrNull { it.isNotEmpty() } ?: ""
        return ServerDialog(sequence, name, title, quickExit, embeds, rows, text, cancelLabel, buttons, inputs, checks)
    }

    private fun dismissWorldDialog(localOnly: Boolean = false) {
        if (localOnly) currentDialog?.let { dismissedDialogSeq = it.sequence }
        shownDialogSeq = 0L
        currentDialog = null
        val gone = dialogOverlay
        dialogOverlay = null
        (gone?.parent as? ViewGroup)?.removeView(gone)
    }

    private fun resetDialogState() {
        dismissedDialogSeq = 0L
        dismissWorldDialog()
    }

    // Poll result arrives on the UI thread (from worldTick). Same sequence =
    // keep the card exactly as it is (the user may be typing); sequence 0 or
    // a new sequence removes/rebuilds.
    private fun handleWorldDialog(raw: String?) {
        val dialog = raw?.takeIf { it.isNotEmpty() }?.let { runCatching { parseWorldDialog(it) }.getOrNull() }
        if (dialog == null) {
            if (shownDialogSeq != 0L) dismissWorldDialog()
            return
        }
        if (dialog.sequence == dismissedDialogSeq) return
        if (dialog.sequence == shownDialogSeq && dialogOverlay != null) return
        val host = worldOverlayHost ?: return
        dismissWorldDialog()
        val renderedButtons = mutableSetOf<Int>()
        val contentCol = vertical().apply { setPadding(0, 0, 0, dp(12)) }
        fun renderInput(input: DlgInput) {
            if (input.placeholder.isNotEmpty()) {
                contentCol.addView(text(input.placeholder, 13f, muted, true).apply { setPadding(0, dp(10), 0, dp(4)) })
            }
            var typeFlags = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            if (input.password) typeFlags = typeFlags or InputType.TYPE_TEXT_VARIATION_PASSWORD
            val edit = EditText(this@MainActivity).apply {
                setSingleLine(true); setText(input.value); setHint(input.placeholder)
                setTextColor(this@MainActivity.foreground); setHintTextColor(this@MainActivity.muted)
                textSize = 15f; minHeight = dp(44); setPadding(dp(12), 0, dp(12), 0)
                background = shape(this@MainActivity.background, 10, this@MainActivity.border)
                inputType = typeFlags
                if (input.password) {
                    transformationMethod = PasswordTransformationMethod.getInstance()
                    importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO
                }
                if (input.maxLength > 0) filters = arrayOf(InputFilter.LengthFilter(input.maxLength))
            }
            input.edit = edit
            contentCol.addView(edit, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(2) })
        }
        fun renderCheck(check: DlgCheck) {
            val box = CheckBox(this@MainActivity).apply {
                text = check.label; isChecked = check.checked
                setTextColor(this@MainActivity.foreground); textSize = 15f
                setPadding(0, dp(6), 0, dp(6))
            }
            check.box = box
            contentCol.addView(box)
        }
        fun renderButton(button: DlgButton, large: Boolean) {
            val btn = action(button.label.ifEmpty { "OK" }, large) { sendDialogButton(dialog, button) }
            contentCol.addView(btn, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(10) })
        }
        if (dialog.rows.isNotEmpty()) {
            for (row in dialog.rows) {
                when (row.kind) {
                    0 -> contentCol.addView(text(row.text, if (row.large) 17f else 15f, foreground, row.large)
                        .apply { setPadding(0, dp(6), 0, 0); setLineSpacing(dp(2).toFloat(), 1f) })
                    1 -> contentCol.addView(View(this@MainActivity),
                        LinearLayout.LayoutParams(-1, dp(if (row.large) 14 else 8)))
                    2 -> dialog.inputs.getOrNull(row.inputIndex)?.let { renderInput(it) }
                    3 -> dialog.checks.getOrNull(row.checkIndex)?.let { renderCheck(it) }
                    4 -> dialog.buttons.getOrNull(row.buttonIndex)?.let {
                        renderedButtons.add(row.buttonIndex); renderButton(it, row.large)
                    }
                }
            }
        } else {
            if (dialog.text.isNotEmpty()) {
                contentCol.addView(text(dialog.text, 15f, foreground).apply {
                    setPadding(0, dp(6), 0, 0); setLineSpacing(dp(2).toFloat(), 1f)
                })
            }
            dialog.inputs.forEach { renderInput(it) }
            dialog.checks.forEach { renderCheck(it) }
        }
        // Footer/otherwise-unrendered buttons still need a way to submit.
        dialog.buttons.forEachIndexed { index, button ->
            if (renderedButtons.add(index)) renderButton(button, button.large)
        }
        // The close footer is pinned to the card below the ScrollView (added
        // to cardBox after it below), so it stays reachable without scrolling.
        val showCloseFooter = dialog.cancelLabel.isNotEmpty() || dialog.quickExit == 1 || dialog.buttons.isEmpty()
        val cardBox = vertical().apply {
            background = shape(surface, 16, border)
            elevation = dp(6).toFloat()
            setPadding(dp(16), dp(14), dp(16), dp(12))
            isClickable = true
            setOnClickListener { }
        }
        cardBox.addView(text(dialog.title.ifEmpty { dialog.name }, 17f, foreground, true))
        // The ScrollView takes whatever card height remains after the title
        // (and the pinned footer below), so long content gets a real bounded
        // viewport to scroll in instead of being measured at full height and
        // clipped by the card edge.
        val scroll = ScrollView(this).apply {
            isFillViewport = false; addView(contentCol)
            // Keep the outer page ScrollView from stealing dialog swipes;
            // returning false lets this ScrollView handle the gesture itself.
            setOnTouchListener { v, e ->
                if (e.actionMasked == MotionEvent.ACTION_DOWN || e.actionMasked == MotionEvent.ACTION_MOVE) {
                    v.parent?.requestDisallowInterceptTouchEvent(true)
                }
                false
            }
        }
        cardBox.addView(scroll, LinearLayout.LayoutParams(-1, 0, 1f))
        if (showCloseFooter) {
            val close = action(dialog.cancelLabel.ifEmpty { "Close" }) { dismissWorldDialog(localOnly = true) }
            cardBox.addView(close, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(10) })
        }
        val overlay = FrameLayout(this).apply {
            setBackgroundColor(Color.argb(110, 0, 0, 0))
            isClickable = true
            // Tap the dim to dismiss an informational dialog (like PC Esc);
            // dialogs with buttons must be answered, so taps are consumed.
            setOnClickListener { if (dialog.buttons.isEmpty()) dismissWorldDialog(localOnly = true) }
        }
        val hostW = host.width
        val cardW = if (hostW > 0) minOf(dp(360), (hostW * 0.86f).toInt()).coerceAtLeast(dp(180)) else dp(360)
        // Bound the card height BEFORE the first measure whenever the host
        // already has a size (the usual case: this runs from a poll long
        // after layout). An exact height here is what lets the weighted
        // ScrollView above receive a bounded share at measure time. When the
        // host has no height yet, fall back to wrap and clamp in the post
        // pass below, which re-measures with the real bound.
        val hostKnown = host.height > 0
        val hostH = if (hostKnown) host.height else dp(430)
        val maxCardH = (hostH * 0.82f).toInt().coerceAtLeast(dp(220))
        val cardHeightParam = if (hostKnown) maxCardH else -2
        overlay.addView(cardBox, FrameLayout.LayoutParams(cardW, cardHeightParam, Gravity.CENTER))
        host.addView(overlay, FrameLayout.LayoutParams(-1, -1))
        dialogOverlay = overlay
        shownDialogSeq = dialog.sequence
        currentDialog = dialog
        scroll.post {
            val hostNow = if (host.height > 0) host.height else dp(430)
            val maxH = (hostNow * 0.82f).toInt().coerceAtLeast(dp(220))
            // Only clamp when actually over the bound (the pre-measure path
            // is already exact, so this is a no-op there) — no loop.
            if (cardBox.height > maxH) {
                cardBox.layoutParams = FrameLayout.LayoutParams(cardW, maxH, Gravity.CENTER)
                scroll.requestLayout()
            }
        }
    }

    // PC WorldPage drawAction field building: embeds first (key|value|),
    // then buttonClicked, then inputs and checkboxes in order, read live.
    private fun sendDialogButton(dialog: ServerDialog, button: DlgButton) {
        fun bad(value: String) = value.contains('|') || value.contains('\r') || value.contains('\n')
        val out = StringBuilder()
        var valid = true
        fun pair(key: String, value: String) {
            if (key.isEmpty() || bad(key) || bad(value)) valid = false
            out.append(key).append('|').append(value).append("|\n")
        }
        dialog.embeds.forEach { (key, value) -> pair(key, value) }
        if (button.id.isNotEmpty()) {
            val clicked = if (button.legacy) button.label else button.id
            if (bad(clicked)) valid = false
            out.append("buttonClicked|").append(clicked).append('\n')
        }
        dialog.inputs.forEach { input ->
            var value = input.edit?.text?.toString() ?: input.value
            if (input.maxLength > 0) value = value.take(input.maxLength)
            if (input.playerPicker && value.isEmpty()) return@forEach
            if (input.callback.isEmpty() || bad(input.callback) || bad(value)) valid = false
            out.append(input.callback).append('|').append(value).append('\n')
        }
        dialog.checks.forEach { check ->
            val on = check.box?.isChecked ?: check.checked
            if (check.callback.isEmpty() || bad(check.callback)) valid = false
            out.append(check.callback).append('|').append(if (on) "1" else "0").append('\n')
        }
        if (!valid) {
            worldInfoView?.text = "Dialog fields cannot contain line breaks or |."
            return
        }
        val botId = worldBotId ?: return
        val fields = out.toString()
        worldInfoView?.text = "Sending dialog…"
        vaultExecutor.execute {
            val queued = runCatching { BotSessions.requestDialogReply(botId, dialog.sequence, fields) }.getOrDefault(false)
            if (!queued) {
                runOnUiThread { if (!isDestroyed) worldInfoView?.text = "Could not queue the dialog reply — connect the bot first" }
                return@execute
            }
            var result = -2
            var spins = 0
            while ((result == -2 || result == -1) && spins < 40) {
                Thread.sleep(200)
                result = runCatching { BotSessions.dialogReplyResult(botId) }.getOrDefault(-1)
                spins++
            }
            val finalResult = result
            runOnUiThread {
                if (!isDestroyed) {
                    when (finalResult) {
                        0 -> { dismissWorldDialog(); worldInfoView?.text = "Dialog sent" }
                        -1, -2 -> worldInfoView?.text = "Dialog reply still pending…"
                        else -> worldInfoView?.text = BotErrorMessages.describe(finalResult) + " ($finalResult)"
                    }
                }
            }
        }
    }

    // Punch/wrench through the session worker, result polled like
    // queueInvAction so pacing/refusals report the core's real answer.
    private fun queueTileAction(kind: Int, x: Int, y: Int, successText: String) {
        val botId = worldBotId ?: return
        worldInfoView?.text = "Sending tile action…"
        vaultExecutor.execute {
            val queued = runCatching { BotSessions.requestTileAction(botId, kind, x, y) }.getOrDefault(false)
            if (!queued) {
                runOnUiThread { if (!isDestroyed) worldInfoView?.text = "Could not queue that tile action — connect the bot first" }
                return@execute
            }
            var result = -2
            var spins = 0
            while ((result == -2 || result == -1) && spins < 40) {
                Thread.sleep(200)
                result = runCatching { BotSessions.tileActionResult(botId) }.getOrDefault(-1)
                spins++
            }
            val finalResult = result
            runOnUiThread {
                if (!isDestroyed) {
                    worldInfoView?.text = when {
                        finalResult == 0 -> successText
                        finalResult == -1 || finalResult == -2 -> "Tile action still pending…"
                        else -> BotErrorMessages.describe(finalResult) + " ($finalResult)"
                    }
                }
            }
        }
    }

    private fun performToolAction() {
        if (worldTool == 0) {
            val local = lastLocalTile
            if (local == null) {
                worldInfoView?.text = "Bot position unknown yet — wait for the world snapshot."
                return
            }
            val tx = local.first + facingDx
            queueTileAction(0, tx, local.second, "Punched tile ($tx, ${local.second})")
        } else {
            val local = lastLocalTile
            val target = lastTappedTile ?: local?.let { (it.first + facingDx) to it.second }
            if (target == null) {
                worldInfoView?.text = "Tap a tile first, then wrench it — or wait for the world snapshot."
                return
            }
            queueTileAction(1, target.first, target.second, "Wrenched tile (${target.first}, ${target.second})")
        }
    }

    private fun onTileLongPressed(tx: Int, ty: Int) {
        lastTappedTile = tx to ty
        val player = lastWorldPlayers.firstOrNull { it.x == tx && it.y == ty && it.netId > 0 && it.color != 1 }
            ?: lastWorldPlayers.firstOrNull { it.x == tx && it.y == ty && it.netId > 0 }
        if (player != null) queueTileAction(2, player.netId, 0, "Wrenched ${player.name}")
        else queueTileAction(1, tx, ty, "Wrenched tile ($tx, $ty)")
    }

    // One frosted Growtopia-style overlay button: translucent dark fill,
    // thin white-alpha stroke, white vector arrow icon. Hold-to-repeat.
    private fun overlayHoldButton(iconRes: Int, sizeDp: Int, radiusDp: Int, iconDp: Int,
                                  dx: Int, dy: Int): FrameLayout =
        FrameLayout(this).apply {
            background = shape(Color.argb(0x59, 0, 0, 0), radiusDp, Color.argb(0x59, 255, 255, 255))
            isClickable = true; isFocusable = true
            contentDescription = when {
                dx < 0 -> "Move left"; dx > 0 -> "Move right"
                dy < 0 -> "Move up"; else -> "Move down"
            }
            addView(ImageView(this@MainActivity).apply {
                setImageResource(iconRes)
                scaleType = ImageView.ScaleType.FIT_CENTER
                imageTintList = ColorStateList.valueOf(Color.WHITE)
            }, FrameLayout.LayoutParams(dp(iconDp), dp(iconDp), Gravity.CENTER))
            setOnTouchListener { view, event ->
                when (event.actionMasked) {
                    MotionEvent.ACTION_DOWN -> {
                        view.alpha = .65f
                        stepToward(dx, dy)
                        startMoveRepeat(dx, dy)
                        true
                    }
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                        view.alpha = 1f
                        stopMoveRepeat()
                        true
                    }
                    else -> true
                }
            }
        }

    // Crop one item's sprite out of its tiles_page atlas into a small crisp
    // icon (144px, nearest-neighbour). Called from worldTick's executor
    // block (AtlasCache is only touched there); returns the cache hit
    // immediately, null whenever the rect/atlas is unavailable — callers
    // keep showing the text/vector fallback in that case.
    private fun itemIconBitmap(itemId: Int): Bitmap? {
        itemIconBitmaps[itemId]?.let { return it }
        val rectText = when (itemId) {
            18 -> fistSpriteRect
            32 -> wrenchSpriteRect
            else -> null
        } ?: return null
        val f = rectText.split('\t')
        if (f.size < 4) return null
        val sx = f[1].toIntOrNull() ?: return null
        val sy = f[2].toIntOrNull() ?: return null
        val size = f[3].toIntOrNull() ?: return null
        if (size <= 0 || sx < 0 || sy < 0) return null
        val page = worldAtlasCache.page(f[0]) ?: return null
        if (sx + size > page.width || sy + size > page.height) return null
        return try {
            val icon = Bitmap.createBitmap(144, 144, Bitmap.Config.ARGB_8888)
            Canvas(icon).drawBitmap(page, Rect(sx, sy, sx + size, sy + size),
                RectF(0f, 0f, 144f, 144f), Paint().apply { isFilterBitmap = false })
            itemIconBitmaps[itemId] = icon
            icon
        } catch (_: Exception) { null } catch (_: OutOfMemoryError) { null }
    }

    // Push any cropped icons into the current hotbar/action views and hide
    // their glyph fallbacks. UI thread only; idempotent across rebuilds —
    // worldPage calls it right after building, worldTick after fetching.
    private fun applyItemIcons() {
        val fist = itemIconBitmaps[18]
        val wrench = itemIconBitmaps[32]
        if (fist != null) {
            hotbarIconViews[0]?.apply { setImageBitmap(fist); visibility = View.VISIBLE }
            hotbarFallbackViews[0]?.visibility = View.GONE
        }
        if (wrench != null) {
            hotbarIconViews[1]?.apply { setImageBitmap(wrench); visibility = View.VISIBLE }
            hotbarFallbackViews[1]?.visibility = View.GONE
            actionIconView?.apply { setImageBitmap(wrench); visibility = View.VISIBLE }
            actionFallbackView?.visibility = View.GONE
        }
    }

    private fun refreshHotbarSelection() {
        val gold = color("#FFC93C")
        hotbarSlotViews.forEachIndexed { index, slot ->
            val isSelected = (index == 0 && worldTool == 0) || (index == 1 && worldTool == 1)
            slot.background = if (isSelected) {
                GradientDrawable().apply {
                    setColor(Color.argb(0x73, 255, 255, 255))
                    cornerRadius = dp(8).toFloat()
                    setStroke(dp(3), gold)
                }
            } else {
                // Empty-slot plate: translucent dark fill, thin light border
                // (the client draws this plate too — there is no slot asset).
                shape(Color.argb(0x59, 0, 0, 0), 8, Color.argb(0x66, 255, 255, 255))
            }
        }
    }

    private fun worldPage() {
        if (!showVaultState()) return
        val data = fleet!!
        if (!BuildConfig.FULL_BOT_PROBE) { unavailablePage(pages[4]); return }
        val live = data.bots.filter { BotSessions.hasSession(it.id) }
        if (live.isEmpty()) {
            val empty = card()
            empty.addView(text("No bot is connected", 18f, foreground, true))
            empty.addView(text("Connect a bot on the Bots page, then its world appears here — the same view the desktop client draws.", 14f, muted)
                .apply { setPadding(0, dp(8), 0, 0); setLineSpacing(dp(2).toFloat(), 1f) })
            content.addView(empty, spaced(18))
            return
        }
        if (worldBotId == null || live.none { it.id == worldBotId }) {
            worldBotId = live.first().id
            lastWorldCommands = null; lastWorldPlayersText = null; lastWorldSignsText = null; lastWorldNameText = null
            lastLocalTile = null; lastTappedTile = null; lastWorldPlayers = emptyList()
            facingDx = 1; worldTool = 0
            fistSpriteRect = null; wrenchSpriteRect = null; itemIconBitmaps.clear()
            resetDialogState()
        }
        val chipsRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        live.forEach { bot ->
            val chip = action(bot.name, bot.id == worldBotId) {
                worldBotId = bot.id
                lastWorldCommands = null; lastWorldPlayersText = null; lastWorldSignsText = null; lastWorldNameText = null
                lastLocalTile = null; lastTappedTile = null; lastWorldPlayers = emptyList()
                facingDx = 1; worldTool = 0
                fistSpriteRect = null; wrenchSpriteRect = null; itemIconBitmaps.clear()
                resetDialogState()
                renderPage(false)
            }
            chipsRow.addView(chip, LinearLayout.LayoutParams(-2, -2).apply {
                marginEnd = dp(8)
            })
        }
        val chipsScroll = HorizontalScrollView(this).apply { isHorizontalScrollBarEnabled = false; addView(chipsRow) }
        content.addView(chipsScroll, spaced(14))
        val isLandscape = resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE
        val nameRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setPadding(0, dp(10), 0, dp(6))
        }
        worldNameView = text("Loading world…", 15f, foreground, true)
        nameRow.addView(worldNameView, LinearLayout.LayoutParams(0, -2, 1f))
        val landscapeToggle = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER
            minimumHeight = dp(36); setPadding(dp(10), dp(4), dp(10), dp(4))
            background = RippleDrawable(
                ColorStateList.valueOf(if (light) Color.argb(28, 0, 0, 0) else Color.argb(46, 255, 255, 255)),
                shape(surface, 12, border), null)
            isClickable = true; isFocusable = true
            addView(ImageView(this@MainActivity).apply {
                setImageResource(if (isLandscape) R.drawable.ic_portrait else R.drawable.ic_landscape)
                scaleType = ImageView.ScaleType.FIT_CENTER
                imageTintList = ColorStateList.valueOf(this@MainActivity.foreground)
            }, LinearLayout.LayoutParams(dp(16), dp(16)))
            addView(text(if (isLandscape) "Portrait" else "Landscape", 12.5f, this@MainActivity.foreground, true).apply {
                setPadding(dp(6), 0, 0, 0)
            })
            setOnClickListener {
                if (saving) return@setOnClickListener
                requestedOrientation = if (resources.configuration.orientation == Configuration.ORIENTATION_LANDSCAPE) {
                    ActivityInfo.SCREEN_ORIENTATION_PORTRAIT
                } else {
                    ActivityInfo.SCREEN_ORIENTATION_SENSOR_LANDSCAPE
                }
                statusHandler.postDelayed({ if (!isDestroyed) renderPage(false) }, 300)
            }
        }
        nameRow.addView(landscapeToggle)
        content.addView(nameRow)
        val canvasView = WorldCanvasView(this).apply {
            onTileTap = { tx, ty -> lastTappedTile = tx to ty; showTileInfo(tx, ty) }
            onTileDoubleTap = { tx, ty -> requestPathfind(tx, ty) }
            onTileLongPress = { tx, ty -> onTileLongPressed(tx, ty) }
        }
        worldCanvas = canvasView
        val canvasCard = card().apply { setPadding(dp(8), dp(8), dp(8), dp(8)) }
        // Growtopia-style overlay ON the canvas: the FrameLayout fills the
        // card, the canvas fills it, and the controls float above. Overlay
        // containers are wrap-sized, so canvas pan/pinch/double-tap still
        // land in the free space between them.
        val overlayHost = FrameLayout(this)
        worldOverlayHost = overlayHost
        overlayHost.addView(canvasView, FrameLayout.LayoutParams(-1, -1))
        // Lower-left driving arrows (hold to repeat).
        val leftCluster = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(dp(14), dp(14), dp(14), dp(14))
        }
        leftCluster.addView(overlayHoldButton(R.drawable.ic_arrow_left, 72, 16, 40, -1, 0),
            LinearLayout.LayoutParams(dp(72), dp(72)).apply { marginEnd = dp(14) })
        leftCluster.addView(overlayHoldButton(R.drawable.ic_arrow_right, 72, 16, 40, 1, 0),
            LinearLayout.LayoutParams(dp(72), dp(72)))
        // Portrait: the hotbar spans nearly the full width, so lift the
        // arrows above it (hotbar row is ~58dp incl. padding/margins);
        // landscape fits side by side like the reference.
        overlayHost.addView(leftCluster,
            FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM or Gravity.START).apply {
                bottomMargin = if (isLandscape) dp(10) else dp(78)
            })
        // Right action stack: jump, wrench/punch, crouch — big translucent
        // circles like the reference, vertically centred on the right.
        val rightCluster = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(14), dp(14), dp(14), dp(14))
        }
        rightCluster.addView(overlayHoldButton(R.drawable.ic_arrow_up, 64, 32, 35, 0, -1),
            LinearLayout.LayoutParams(dp(64), dp(64)).apply { bottomMargin = dp(14) })
        val actionButton = FrameLayout(this).apply {
            background = shape(Color.argb(0x59, 0, 0, 0), 32, Color.argb(0x59, 255, 255, 255))
            isClickable = true; isFocusable = true
            contentDescription = "Punch or wrench"
            setOnClickListener { performToolAction() }
            // Emoji glyph is the fallback until the real wrench sprite is
            // cropped (worldTick); applyItemIcons swaps the ImageView in.
            val fallback = ImageView(this@MainActivity).apply {
                setImageResource(R.drawable.ic_wrench)
                scaleType = ImageView.ScaleType.FIT_CENTER
                imageTintList = ColorStateList.valueOf(Color.WHITE)
            }
            actionFallbackView = fallback
            addView(fallback, FrameLayout.LayoutParams(dp(34), dp(34), Gravity.CENTER))
            val iconPad = dp(12)
            val icon = ImageView(this@MainActivity).apply {
                scaleType = ImageView.ScaleType.FIT_CENTER
                setPadding(iconPad, iconPad, iconPad, iconPad)
                visibility = View.GONE
            }
            actionIconView = icon
            addView(icon, FrameLayout.LayoutParams(-1, -1, Gravity.CENTER))
        }
        rightCluster.addView(actionButton,
            LinearLayout.LayoutParams(dp(64), dp(64)).apply { bottomMargin = dp(14) })
        rightCluster.addView(overlayHoldButton(R.drawable.ic_arrow_down, 64, 32, 35, 0, 1),
            LinearLayout.LayoutParams(dp(64), dp(64)))
        overlayHost.addView(rightCluster,
            FrameLayout.LayoutParams(-2, -2, Gravity.CENTER_VERTICAL or Gravity.END))
        // Bottom-centre hotbar: fist, wrench, then honest empty slots.
        hotbarSlotViews.clear(); hotbarIconViews.clear(); hotbarFallbackViews.clear()
        val screenWidthDp = resources.configuration.screenWidthDp
        val slotDp = ((screenWidthDp - 96).coerceAtLeast(280) / 10).coerceIn(28, 46)
        val gapDp = if (slotDp >= 40) 4 else 3
        val hotbar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(dp(6), dp(6), dp(6), dp(6))
            background = shape(Color.argb(0xCC, 0x0D, 0x11, 0x17), 14, Color.argb(0x40, 255, 255, 255))
        }
        val slotIconPadPx = dp((slotDp * 0.2f).toInt().coerceAtLeast(4))
        for (index in 0 until 10) {
            // Each slot is a plate container: refreshHotbarSelection paints
            // the plate/border on it, glyph fallback sits under the real
            // sprite ImageView (slots 1-2), tiny index number top-left.
            val slot = FrameLayout(this).apply {
                isClickable = true; isFocusable = true
                contentDescription = when (index) { 0 -> "Fist"; 1 -> "Wrench"; else -> "Empty slot ${index + 1}" }
                setOnClickListener {
                    when (index) {
                        0 -> { worldTool = 0; refreshHotbarSelection(); worldInfoView?.text = "Fist selected" }
                        1 -> { worldTool = 1; refreshHotbarSelection(); worldInfoView?.text = "Wrench selected" }
                        else -> worldInfoView?.text = "Empty slot"
                    }
                }
                addView(TextView(this@MainActivity).apply {
                    text = "${index + 1}"; textSize = 9f; setTextColor(muted); includeFontPadding = false
                }, FrameLayout.LayoutParams(-2, -2, Gravity.TOP or Gravity.START).apply {
                    leftMargin = dp(3); topMargin = dp(2)
                })
                if (index == 0 || index == 1) {
                    val glyph = TextView(this@MainActivity).apply {
                        text = if (index == 0) "Fist" else "Wrench"
                        textSize = if (slotDp >= 40) 11f else 8f; gravity = Gravity.CENTER; includeFontPadding = false
                        setTextColor(muted); maxLines = 1; ellipsize = android.text.TextUtils.TruncateAt.END
                    }
                    hotbarFallbackViews[index] = glyph
                    addView(glyph, FrameLayout.LayoutParams(-1, -1, Gravity.CENTER))
                    val icon = ImageView(this@MainActivity).apply {
                        scaleType = ImageView.ScaleType.FIT_CENTER
                        setPadding(slotIconPadPx, slotIconPadPx, slotIconPadPx, slotIconPadPx)
                        visibility = View.GONE
                    }
                    hotbarIconViews[index] = icon
                    addView(icon, FrameLayout.LayoutParams(-1, -1, Gravity.CENTER))
                }
            }
            hotbarSlotViews.add(slot)
            hotbar.addView(slot, LinearLayout.LayoutParams(dp(slotDp), dp(slotDp)).apply {
                if (index < 9) marginEnd = dp(gapDp)
            })
        }
        overlayHost.addView(hotbar,
            FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL).apply {
                bottomMargin = dp(10)
            })
        refreshHotbarSelection()
        applyItemIcons()
        val canvasHeightPx = if (isLandscape) {
            // Screen-height budget: header + nav + chips + name row + spacing
            // after hiding the title block ≈ 216dp of chrome; floor keeps the
            // canvas usable on short screens.
            dp((resources.configuration.screenHeightDp - 216).coerceAtLeast(170))
        } else {
            dp(430)
        }
        canvasCard.addView(overlayHost, LinearLayout.LayoutParams(-1, canvasHeightPx))
        content.addView(canvasCard, spaced(6))
        // Stop stays reachable under the canvas (the reference has no stop
        // control, but a walking bot needs one); small and left-aligned.
        val stopRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setPadding(0, dp(8), 0, 0)
        }
        val stopWalkButton = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            minimumHeight = dp(36); setPadding(dp(12), dp(4), dp(12), dp(4))
            background = RippleDrawable(
                ColorStateList.valueOf(if (light) Color.argb(28, 0, 0, 0) else Color.argb(46, 255, 255, 255)),
                shape(surface, 12, border), null)
            isClickable = true; isFocusable = true
            addView(ImageView(this@MainActivity).apply {
                setImageResource(R.drawable.ic_stop)
                scaleType = ImageView.ScaleType.FIT_CENTER
                imageTintList = ColorStateList.valueOf(this@MainActivity.foreground)
            }, LinearLayout.LayoutParams(dp(13), dp(13)))
            addView(text("Stop walk", 12.5f, this@MainActivity.foreground, true).apply { setPadding(dp(6), 0, 0, 0) })
            setOnClickListener {
                if (saving) return@setOnClickListener
                stopMoveRepeat()
                val botId = worldBotId
                if (botId != null) vaultExecutor.execute { runCatching { BotSessions.stopWalk(botId) } }
                worldInfoView?.text = "Walk stopped. Double-tap a tile to walk there."
            }
        }
        stopRow.addView(stopWalkButton)
        content.addView(stopRow)
        worldInfoView = text("Tap tile to inspect · double-tap to walk · long-press to wrench · drag/pinch canvas.", 13f, muted)
            .apply { setPadding(dp(4), dp(8), dp(4), 0); setLineSpacing(dp(2).toFloat(), 1f) }
        content.addView(worldInfoView)
        statusHandler.post(worldTick)
    }

    private fun databasePage() {
        if (!BuildConfig.FULL_BOT_PROBE) { unavailablePage(pages[6]); return }
        if (LicenseRuntime.state !is LicenseResult.Available) {
            itemResults = null
            content.addView(text("Activate a license with database access to search items.", 14f, muted), spaced(20))
            return
        }
        val note = text("Search the bundled Windows item database (version 26). Item data can become outdated.", 14f, muted)
        note.setLineSpacing(dp(3).toFloat(), 1f); content.addView(note, spaced(16))
        val search = formField(content, "Item name or ID", itemQuery, hint = "Example: Dirt Seed or 3")
        content.addView(action(if (itemSearchRunning) "Searching…" else "Search", true) {
            val query = search.text.toString().trim()
            if (query.isEmpty() || query.toByteArray(Charsets.UTF_8).size > 128) { message("Enter an item name or ID"); return@action }
            searchItems(query)
        }, spaced(12))
        content.addView(text(itemSearchMessage, 13f, muted), spaced(16))
        itemResults?.forEach { row ->
            val parts = row.split('\t', limit = 3)
            if (parts.size == 3) {
                val panel = card()
                panel.addView(text(parts[2], 16f, foreground, true))
                panel.addView(text("ID ${parts[0]}" + if (parts[1] == "1") " · Seed" else "", 13f, muted).apply { setPadding(0, dp(6), 0, 0) })
                panel.addView(action("Copy ID") {
                    val clipboard = getSystemService(android.content.Context.CLIPBOARD_SERVICE) as android.content.ClipboardManager
                    clipboard.setPrimaryClip(android.content.ClipData.newPlainText("Item ID", parts[0]))
                    message("Item ID copied")
                }, spaced(10))
                content.addView(panel, spaced(10))
            }
        }
    }
    private fun searchItems(query: String) {
        if (itemSearchRunning) return
        itemSearchRunning = true; itemQuery = query; itemResults = null; itemSearchMessage = "Searching…"
        if (selected == 6) renderPage(false)
        val app = applicationContext
        vaultExecutor.execute {
            val result = try { if (NativeLogin.initialize(app)) NativeLogin.nativeSearchItems(query)?.toList() else null }
                catch (_: Exception) { null } catch (_: LinkageError) { null }
            runOnUiThread { if (!isDestroyed) {
                itemSearchRunning = false
                itemResults = result
                itemSearchMessage = when {
                    result == null -> "Item database requires an active license with database access."
                    result.isEmpty() -> "No items found."
                    else -> "${result.size} result(s), up to 50 shown. Tap Copy ID to use one."
                }
                if (selected == 6) renderPage(false)
            } }
        }
    }
    private fun proxyPage() {
        if (!showVaultState()) return
        val data = fleet!!
        val note = text(if (BuildConfig.FULL_BOT_PROBE) "Test checks SOCKS5 authentication and UDP association. It does not verify game reachability or UDP data." else "SOCKS5 settings are encrypted on this device. Proxy testing is not available in this build.", 14f, muted)
        note.setLineSpacing(dp(3).toFloat(), 1f); content.addView(note, spaced(18))
        val proxyAddRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        proxyAddRow.addView(action("+  Add proxy", true) { proxyForm(null) }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(6) })
        val bulkProxyButton = action("Bulk import") { bulkProxyForm() }.apply {
            textSize = 12.5f; maxLines = 1; setPadding(dp(8), dp(6), dp(8), dp(6))
        }
        proxyAddRow.addView(bulkProxyButton, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(6) })
        content.addView(proxyAddRow, spaced(20))
        if (data.proxies.isEmpty()) {
            val empty = card(); empty.addView(text("No proxies yet", 18f, foreground, true))
            empty.addView(text("Add a SOCKS5 proxy and assign it to a bot.", 14f, muted).apply { setPadding(0, dp(8), 0, 0) })
            content.addView(empty, spaced(12))
        }
        data.proxies.forEach { proxy ->
            val panel = card(); panel.addView(text(proxy.name, 18f, foreground, true))
            panel.addView(text("${proxy.host}:${proxy.port}", 14f, muted).apply { setPadding(0, dp(6), 0, 0) })
            val assigned = data.bots.count { it.proxyId == proxy.id }
            panel.addView(text("$assigned assigned · ${proxyTestResults[proxy.id] ?: "Not tested"}", 13f, accent).apply { setPadding(0, dp(12), 0, 0) })
            if (BuildConfig.FULL_BOT_PROBE) panel.addView(action("Test proxy") { testProxy(proxy) }, spaced(10))
            val buttons = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; setPadding(0, dp(12), 0, 0) }
            buttons.addView(action("Edit") { if (data.bots.any { it.proxyId == proxy.id && BotSessions.hasSession(it.id) }) message("Stop assigned bots before editing") else proxyForm(proxy) }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(6) })
            buttons.addView(action("Remove") { if (data.bots.any { it.proxyId == proxy.id && BotSessions.hasSession(it.id) }) message("Stop assigned bots before removing") else confirmRemoveProxy(proxy) }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(6) })
            panel.addView(buttons); content.addView(panel, spaced(12))
        }
    }
    private fun testProxy(proxy: ProxyRecord) {
        if (proxyTestResults[proxy.id] == "Testing…") return
        proxyTestResults[proxy.id] = "Testing…"
        if (selected == 5) renderPage(false)
        val app = applicationContext
        proxyExecutor.execute {
            val result = try {
                if (!NativeLogin.initialize(app)) 0
                else NativeLogin.nativeTestProxy(proxy.host, proxy.port, proxy.username, proxy.password)
            } catch (_: Exception) { 0 } catch (_: LinkageError) { 0 }
            runOnUiThread {
                if (!isDestroyed) {
                    if (fleet?.proxies?.firstOrNull { it.id == proxy.id } == proxy) {
                        proxyTestResults[proxy.id] = when (result) {
                            1 -> "SOCKS5 and UDP association accepted"
                            2 -> "SOCKS5 accepted; UDP association unavailable"
                            3 -> "Proxy check failed"
                            else -> "Proxy check unavailable"
                        }
                    } else proxyTestResults.remove(proxy.id)
                    if (selected == 5) renderPage(false)
                }
            }
        }
    }
    private fun formField(container: LinearLayout, label: String, initial: String = "", secret: Boolean = false,
                          numeric: Boolean = false, hint: String = ""): EditText {
        container.addView(text(label, 13f, foreground, true).apply { setPadding(0, dp(14), 0, dp(4)) })
        return EditText(this).apply {
            setSingleLine(true); setText(initial); setHint(hint); setTextColor(this@MainActivity.foreground); setHintTextColor(muted)
            inputType = when {
                numeric -> InputType.TYPE_CLASS_NUMBER
                secret -> InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
                else -> InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            }
            if (secret) importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO
            textSize = 16f; minHeight = dp(48); setPadding(dp(12), 0, dp(12), 0)
            background = shape(this@MainActivity.background, 10, border)
            container.addView(this, LinearLayout.LayoutParams(-1, -2))
        }
    }
    // Our own dropdown field: looks like the other form fields and opens our
    // custom popup instead of the native Spinner dropdown.
    inner class ZephyrSpinner(context: Context) : TextView(context) {
        var options: List<String> = emptyList()
        var spinnerTitle: String = "Select"
        var selectedItemPosition: Int = 0
            set(value) {
                field = value.coerceIn(0, maxOf(0, options.lastIndex))
                text = options.getOrNull(field) ?: ""
            }
        var onItemSelectedListener: AdapterView.OnItemSelectedListener? = null

        fun setSelection(position: Int, notify: Boolean = true) {
            selectedItemPosition = position
            if (notify) onItemSelectedListener?.onItemSelected(null, this, selectedItemPosition, selectedItemPosition.toLong())
        }

        init {
            textSize = 15f
            setTextColor(this@MainActivity.foreground)
            gravity = Gravity.CENTER_VERTICAL
            minHeight = dp(48)
            setPadding(dp(12), 0, dp(12), 0)
            background = shape(surface, 10, border)
            setEndIcon(this, R.drawable.ic_chevron_down, 16, this@MainActivity.foreground)
            setOnClickListener {
                if (options.isEmpty()) return@setOnClickListener
                dialogBuilder(spinnerTitle)
                    .setSingleChoiceItems(options.toTypedArray(), selectedItemPosition) { dialog, which ->
                        setSelection(which)
                        dialog.dismiss()
                    }
                    .setNegativeButton("Cancel", null).show()
            }
        }
    }

    private fun formSpinner(container: LinearLayout, label: String, options: List<String>, initial: Int): ZephyrSpinner {
        container.addView(text(label, 13f, foreground, true).apply { setPadding(0, dp(14), 0, dp(4)) })
        return ZephyrSpinner(this).apply {
            this.options = options
            spinnerTitle = label
            selectedItemPosition = initial
            contentDescription = label
            container.addView(this, LinearLayout.LayoutParams(-1, -2))
        }
    }

    // -----------------------------------------------------------------------
    // Custom popups, made by us: a dimmed overlay holding a centred Zephyr
    // card in the activity window. PopupBuilder mirrors the slice of
    // AlertDialog.Builder this activity used (title/message/view, single
    // choice items, positive/negative buttons, cancelable flags), so call
    // sites only changed their factory. No android.app.AlertDialog anywhere.
    // -----------------------------------------------------------------------
    inner class PopupBuilder(private var dialogTitle: String) {
        internal var contentView: View? = null
        internal var messageText: String? = null
        internal var items: Array<out CharSequence>? = null
        internal var checkedItem: Int = -1
        internal var itemsListener: DialogInterface.OnClickListener? = null
        internal var positiveLabel: String? = null
        internal var positiveListener: DialogInterface.OnClickListener? = null
        internal var negativeLabel: String? = null
        internal var negativeListener: DialogInterface.OnClickListener? = null

        fun setTitle(title: CharSequence) = apply { dialogTitle = title.toString() }
        fun setView(view: View?) = apply { contentView = view }
        fun setMessage(message: CharSequence?) = apply { messageText = message?.toString() }
        fun setSingleChoiceItems(items: Array<out CharSequence>, checkedItem: Int,
                                 listener: DialogInterface.OnClickListener) = apply {
            this.items = items; this.checkedItem = checkedItem; this.itemsListener = listener
        }
        fun setPositiveButton(text: CharSequence, listener: DialogInterface.OnClickListener?) = apply {
            positiveLabel = text.toString(); positiveListener = listener
        }
        fun setNegativeButton(text: CharSequence, listener: DialogInterface.OnClickListener?) = apply {
            negativeLabel = text.toString(); negativeListener = listener
        }
        fun create(): ZephyrDialog = ZephyrDialog(this)
        fun show(): ZephyrDialog = create().also { it.show() }
        internal fun titleText() = dialogTitle
    }

    inner class ZephyrDialog(private val builder: PopupBuilder) : DialogInterface {
        private var showing = false
        private var overlay: FrameLayout? = null
        private var positiveView: TextView? = null
        private var negativeView: TextView? = null
        private var onShow: DialogInterface.OnShowListener? = null
        private var onDismiss: DialogInterface.OnDismissListener? = null
        private var cancelableState: Boolean = true
        val cancelable: Boolean get() = cancelableState
        private var touchOutside: Boolean = true

        val window: android.view.Window? get() = this@MainActivity.window

        fun setOnShowListener(listener: DialogInterface.OnShowListener?) { onShow = listener }
        fun setOnDismissListener(listener: DialogInterface.OnDismissListener?) { onDismiss = listener }
        fun setCancelable(value: Boolean) { cancelableState = value }
        fun setCanceledOnTouchOutside(value: Boolean) { touchOutside = value }
        fun getButton(which: Int): TextView = when (which) {
            DialogInterface.BUTTON_POSITIVE -> positiveView
            DialogInterface.BUTTON_NEGATIVE -> negativeView
            else -> null
        } ?: throw IllegalStateException("No such popup button")

        override fun cancel() { if (cancelable) dismiss() }

        override fun dismiss() {
            if (!showing) return
            showing = false
            openPopups.remove(this)
            val gone = overlay; overlay = null
            if (gone != null) {
                gone.animate().alpha(0f).setDuration(110)
                    .withEndAction { (gone.parent as? ViewGroup)?.removeView(gone) }
            }
            if (openPopups.isEmpty()) window?.clearFlags(WindowManager.LayoutParams.FLAG_SECURE)
            onDismiss?.onDismiss(this)
        }

        fun show() {
            if (showing || this@MainActivity.isDestroyed) return
            val root = window?.decorView as? ViewGroup ?: return
            showing = true
            openPopups.add(this)

            val scrim = FrameLayout(this@MainActivity).apply {
                setBackgroundColor(color(if (light) "#66000000" else "#8C000000"))
                isClickable = true
                contentDescription = builder.titleText()
                setOnClickListener { if (cancelable && touchOutside) dismiss() }
            }
            val cardBox = vertical().apply {
                background = shape(surface, 16, border)
                elevation = dp(6).toFloat()
                setPadding(dp(20), dp(18), dp(20), dp(14))
                isClickable = true
                setOnClickListener { }
            }
            cardBox.addView(text(builder.titleText(), 19f, foreground, true))

            builder.messageText?.let { msg ->
                cardBox.addView(text(msg, 14f, foreground).apply {
                    setPadding(0, dp(10), 0, 0)
                    setLineSpacing(dp(2).toFloat(), 1f)
                })
            }

            builder.items?.let { items ->
                var checked = builder.checkedItem
                val rows = vertical()
                val rowDots = mutableListOf<ImageView>()
                val rowLabels = mutableListOf<TextView>()
                fun paintRows() {
                    rowLabels.forEachIndexed { index, label ->
                        val on = index == checked
                        label.text = items[index]
                        label.setTextColor(if (on) this@MainActivity.foreground else muted)
                        rowDots[index].setImageResource(if (on) R.drawable.ic_dot_filled else R.drawable.ic_dot_ring)
                        rowDots[index].imageTintList = ColorStateList.valueOf(if (on) foreground else muted)
                    }
                }
                items.forEachIndexed { index, _ ->
                    val row = LinearLayout(this@MainActivity).apply {
                        orientation = LinearLayout.HORIZONTAL
                        gravity = Gravity.CENTER_VERTICAL
                        minimumHeight = dp(48)
                        setPadding(dp(10), dp(4), dp(10), dp(4))
                        isClickable = true; isFocusable = true
                        setOnClickListener {
                            checked = index
                            paintRows()
                            builder.itemsListener?.onClick(this@ZephyrDialog, index)
                        }
                    }
                    val dot = ImageView(this@MainActivity).apply {
                        scaleType = ImageView.ScaleType.FIT_CENTER
                    }
                    row.addView(dot, LinearLayout.LayoutParams(dp(12), dp(12)))
                    val label = text(items[index].toString(), 15f, foreground).apply {
                        setPadding(dp(10), 0, 0, 0)
                    }
                    row.addView(label, LinearLayout.LayoutParams(0, -2, 1f))
                    rowDots.add(dot)
                    rowLabels.add(label)
                    rows.addView(row)
                }
                paintRows()
                val scroll = ScrollView(this@MainActivity).apply { addView(rows) }
                cardBox.addView(scroll, boundedHeight(scroll, 0.45f).apply { topMargin = dp(8) })
            }

            builder.contentView?.let { content ->
                val wrapped = if (content is ScrollView) content
                    else ScrollView(this@MainActivity).apply { isFillViewport = false; addView(content) }
                cardBox.addView(wrapped, boundedHeight(wrapped, 0.58f).apply { topMargin = dp(10) })
            }

            if (builder.positiveLabel != null || builder.negativeLabel != null) {
                val row = LinearLayout(this@MainActivity).apply {
                    orientation = LinearLayout.HORIZONTAL
                    setPadding(0, dp(14), 0, 0)
                }
                builder.negativeLabel?.let { label ->
                    val button = action(label, false) {
                        builder.negativeListener?.onClick(this@ZephyrDialog, DialogInterface.BUTTON_NEGATIVE)
                        dismiss()
                    }
                    negativeView = button
                    row.addView(button, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(6) })
                }
                builder.positiveLabel?.let { label ->
                    val button = action(label, true) {
                        builder.positiveListener?.onClick(this@ZephyrDialog, DialogInterface.BUTTON_POSITIVE)
                        dismiss()
                    }
                    positiveView = button
                    row.addView(button, LinearLayout.LayoutParams(0, -2, 1f).apply {
                        marginStart = if (builder.negativeLabel != null) dp(6) else 0
                    })
                }
                cardBox.addView(row)
            }

            overlay = scrim
            scrim.addView(cardBox, FrameLayout.LayoutParams(-1, -2, Gravity.CENTER).apply {
                leftMargin = dp(22); rightMargin = dp(22)
            })
            root.addView(scrim, FrameLayout.LayoutParams(-1, -1))
            scrim.alpha = 0f
            cardBox.translationY = dp(10).toFloat()
            scrim.animate().alpha(1f).setDuration(160).start()
            cardBox.animate().translationY(0f).setDuration(160).start()
            onShow?.onShow(this)
        }

        // Bounds a scrollable popup body to a share of the screen height so
        // long forms scroll inside the card instead of pushing buttons off.
        private fun boundedHeight(scroll: ScrollView, share: Float): LinearLayout.LayoutParams {
            val metrics = resources.displayMetrics
            val maxPx = (metrics.heightPixels * share).toInt()
            val widthSpec = View.MeasureSpec.makeMeasureSpec(
                metrics.widthPixels - dp(88), View.MeasureSpec.AT_MOST)
            scroll.measure(widthSpec, View.MeasureSpec.makeMeasureSpec(metrics.heightPixels, View.MeasureSpec.AT_MOST))
            val height = scroll.measuredHeight.coerceIn(dp(48), maxPx)
            return LinearLayout.LayoutParams(-1, height)
        }
    }

    private fun dialogBuilder(title: String): PopupBuilder = PopupBuilder(title)
    private fun form(title: String, fill: (LinearLayout) -> (() -> VaultData?)) {
        val fields = vertical().apply { setPadding(dp(22), 0, dp(22), dp(10)) }
        val build = fill(fields)
        val error = text("", 13f, color(if (light) "#A2202A" else "#F09292")).apply { setPadding(0, dp(8), 0, 0) }
        fields.addView(error)
        val scroll = ScrollView(this).apply { isFillViewport = false; addView(fields) }
        val dialog = dialogBuilder(title).setView(scroll).setNegativeButton("Cancel", null)
            .setPositiveButton("Save", null).create()
        dialog.setCanceledOnTouchOutside(false)
        dialog.window?.setFlags(WindowManager.LayoutParams.FLAG_SECURE, WindowManager.LayoutParams.FLAG_SECURE)
        dialog.setOnShowListener {
            dialog.window?.setFlags(WindowManager.LayoutParams.FLAG_SECURE, WindowManager.LayoutParams.FLAG_SECURE)
            dialog.window?.setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE)
            dialog.getButton(DialogInterface.BUTTON_POSITIVE).setOnClickListener {
                val next = try { build() } catch (e: IllegalArgumentException) { error.text = e.message ?: "Check the fields"; null }
                if (next != null) {
                    try { VaultStore.validate(next) } catch (e: IllegalArgumentException) { error.text = e.message ?: "Check the fields"; return@setOnClickListener }
                    dialog.getButton(DialogInterface.BUTTON_POSITIVE).isEnabled = false
                    dialog.getButton(DialogInterface.BUTTON_NEGATIVE).isEnabled = false
                    dialog.setCancelable(false)
                    saveFleet(next) { success ->
                        if (success) dialog.dismiss() else {
                            error.text = "Could not save. Data may have changed; close and reopen this form, then try again."
                            dialog.getButton(DialogInterface.BUTTON_POSITIVE).isEnabled = true
                            dialog.getButton(DialogInterface.BUTTON_NEGATIVE).isEnabled = true
                            dialog.setCancelable(true)
                        }
                    }
                }
            }
        }
        dialog.show()
    }
    private fun saveFleet(next: VaultData, done: (Boolean) -> Unit = {}) {
        if (saving || fleet == null) return
        val baseline = fleet ?: return
        saving = true
        vaultExecutor.execute {
            // A license heartbeat or refreshed token may have updated the vault while
            // the form was open. Never overwrite that newer encrypted data.
            var latest: VaultData? = null
            val result = runCatching {
                latest = vault.load()
                check(latest == baseline) { "Fleet changed while editing" }
                // Remove the engine's encrypted copy and in-memory hold before
                // deleting the primary vault record. Failure keeps that record.
                val remainingIds = next.bots.map { it.id }.toSet()
                baseline.bots.filter { it.id !in remainingIds }.forEach {
                    check(NativeLogin.forgetEngineBot(applicationContext, it.rid)) { "Engine credential removal failed" }
                }
                vault.save(next)
            }
            runOnUiThread {
                if (!isDestroyed) {
                    saving = false
                    if (result.isSuccess) {
                        proxyTestResults.keys.removeAll { id ->
                            baseline.proxies.firstOrNull { it.id == id } != next.proxies.firstOrNull { it.id == id }
                        }
                        fleet = next; renderPage(false)
                    }
                    else if (latest != null) { fleet = latest; renderPage(false) }
                    done(result.isSuccess)
                }
            }
        }
    }
    private fun botForm(old: BotRecord?) {
        val data = fleet ?: return
        formGoogleCaptured = false
        form(if (old == null) "Add bot" else "Edit bot") { fields ->
            val name = formField(fields, "Bot name", old?.name ?: "", hint = "Optional for Google / ltoken")
            val initialMode = if (old?.loginType == "ltoken") 2 else 0
            val login = formSpinner(fields, "Login method", listOf("GrowID + password", "Google", "ltoken"), initialMode)

            val growIdBox = vertical().apply { fields.addView(this) }
            val loginId = formField(growIdBox, "GrowID", old?.loginId ?: "", hint = "Required for GrowID login")

            val secretBox = vertical().apply { fields.addView(this) }
            val secretLabel = text("Password or ltoken", 13f, foreground, true).apply { setPadding(0, dp(14), 0, dp(4)) }
            secretBox.addView(secretLabel)
            val secret = EditText(this).apply {
                setSingleLine(true)
                setHint(if (old == null) "Required" else "Leave blank to keep existing")
                setTextColor(this@MainActivity.foreground); setHintTextColor(muted)
                inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_PASSWORD or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
                importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO
                textSize = 16f; minHeight = dp(48); setPadding(dp(12), 0, dp(12), 0)
                background = shape(this@MainActivity.background, 10, border)
                secretBox.addView(this, LinearLayout.LayoutParams(-1, -2))
            }

            val googleBox = vertical().apply { fields.addView(this) }
            val googleEmail = formField(googleBox, "Google email (optional)", hint = "Pre-fills Google sign-in")
            val googleDirect = CheckBox(this).apply {
                text = "Bypass proxy for Google dashboard"
                setTextColor(this@MainActivity.foreground)
                minHeight = dp(44)
                googleBox.addView(this)
            }
            val googleStatus = text(
                if (old?.loginType == "ltoken" && old.secret.isNotEmpty()) "Existing token stored" else "Sign in with Google to capture ltoken",
                12f, muted
            ).apply { setPadding(0, dp(6), 0, dp(6)) }
            var capturedGoogleToken = ""
            var googleRid = old?.rid ?: ""
            var googleMac = old?.mac ?: ""
            var googleWk = old?.wk ?: ""
            var googleAccountName = ""
            var googleBusy = false

            val choices = listOf("Direct connection") + data.proxies.map { it.name }
            val proxy = formSpinner(fields, "Connection", choices, if (old?.proxyId == null) 0 else 1 + data.proxies.indexOfFirst { it.id == old.proxyId }.coerceAtLeast(0))
            val serverOverride = formField(fields, "Server override (GTPS)", old?.serverOverride ?: "",
                hint = "Leave blank for retail: host or host:port of a private server")

            val googleButton = action("Sign in with Google", true) {
                if (googleBusy) return@action
                if (!BuildConfig.LOGIN_PROBE) {
                    message("Google sign-in requires the login engine")
                    return@action
                }
                googleBusy = true
                googleStatus.text = "Fetching Google sign-in URL..."
                googleStatus.setTextColor(muted)
                val selectedProxy = if (googleDirect.isChecked || proxy.selectedItemPosition == 0) null
                else data.proxies.getOrNull(proxy.selectedItemPosition - 1)
                val emailText = googleEmail.text.toString().trim()
                val typedName = name.text.toString().trim()
                val app = applicationContext
                vaultExecutor.execute {
                    val ready = runCatching { NativeLogin.initialize(app) }.getOrDefault(false)
                    if (!ready) {
                        runOnUiThread {
                            googleBusy = false
                            if (!isDestroyed) {
                                googleStatus.text = "Native engine unavailable"
                                googleStatus.setTextColor(errorInk)
                            }
                        }
                        return@execute
                    }
                    if (googleRid.isEmpty() || googleMac.isEmpty() || googleWk.isEmpty()) {
                        val ids = NativeLogin.nativeNewIdentity()
                        if (ids != null && ids.size == 3 && ids.none { it.isEmpty() }) {
                            googleRid = ids[0]; googleMac = ids[1]; googleWk = ids[2]
                        }
                    }
                    val reply = runCatching {
                        NativeLogin.nativeFetchGoogleSignInUrl(
                            googleRid, googleMac, googleWk,
                            selectedProxy?.host ?: "", selectedProxy?.port ?: 0,
                            selectedProxy?.username ?: "", selectedProxy?.password ?: ""
                        )
                    }.getOrNull() ?: "ERR\tFailed to contact Growtopia dashboard"
                    runOnUiThread {
                        googleBusy = false
                        if (isDestroyed) return@runOnUiThread
                        val suggested = typedName.ifEmpty {
                            val chars = "abcdefghijkmnpqrstuvwxyz23456789"
                            "zeph" + (1..6).map { chars.random() }.joinToString("")
                        }
                        // Sentinel's flow: a Growtopia page opened in the real
                        // browser; Google signs the user in there and the
                        // grow:// redirect comes back to onNewIntent. The
                        // in-app WebView cannot be used: Google blocks its own
                        // OAuth from embedded webviews.
                        fun launch(target: String, note: String) {
                            val pending = PendingGoogleSignIn(googleRid, googleMac, googleWk, { token ->
                                capturedGoogleToken = token
                                formGoogleCaptured = true
                                if (name.text.toString().trim().isEmpty()) {
                                    name.setText(suggested)
                                }
                                googleStatus.text = "Google sign-in succeeded; tap Save to store bot"
                                googleStatus.setTextColor(accent)
                            })
                            pendingGoogleSignIn = pending
                            googleStatus.text = note
                            googleStatus.setTextColor(warningInk)
                            // Sentinel polls the pending redirect for ~60 s and
                            // then fails the attempt; mirror that here so a
                            // browser that never comes back (validate refused,
                            // tab closed) cannot hang the form forever.
                            statusHandler.postDelayed({
                                if (!isDestroyed && pendingGoogleSignIn === pending) {
                                    pendingGoogleSignIn = null
                                    googleStatus.text = "Google sign-in timed out in the browser — tap Sign in with Google again for a fresh link and finish it without reloading tabs"
                                    googleStatus.setTextColor(errorInk)
                                }
                            }, 75_000)
                            runCatching {
                                startActivity(Intent(Intent.ACTION_VIEW, Uri.parse(target)))
                            }.onFailure {
                                pendingGoogleSignIn = null
                                googleStatus.text = "No browser is available for Google sign-in"
                                googleStatus.setTextColor(errorInk)
                            }
                        }
                        if (!reply.startsWith("OK\t")) {
                            // The dashboard's KLV POST is rate limited right
                            // now ("Please try login again."). The plain
                            // login-choice page needs no KLV, and the browser
                            // completes the same Google redirect from there.
                            val plain = runCatching { NativeLogin.nativeLoginChoiceUrl() }.getOrNull()
                            if (!plain.isNullOrEmpty()) {
                                launch(plain, "Dashboard busy; opening the Growtopia web login instead")
                            } else {
                                googleStatus.text = reply.removePrefix("ERR\t")
                                googleStatus.setTextColor(errorInk)
                            }
                            return@runOnUiThread
                        }
                        val url = reply.removePrefix("OK\t")
                        launch(url, "Finish the sign-in in the browser; Zephyr captures the token")
                    }
                }
            }
            googleBox.addView(googleButton, spaced(8))
            googleBox.addView(googleStatus)
            // Fallback for browsers that never fire the grow:// intent (the
            // validate page stays in the tab): paste the address-bar link
            // it lands on and Zephyr completes the exchange from it.
            val pasteLink = formField(googleBox, "Browser result link", hint = "Optional: paste the grow:// or token= link the browser lands on")
            googleBox.addView(action("Use pasted link") {
                val text = pasteLink.text.toString().trim()
                if (text.isEmpty()) { message("Paste the browser link first"); return@action }
                if (pendingGoogleSignIn == null) {
                    message("Start the Google sign-in first, then paste its result link")
                    return@action
                }
                val uri = runCatching { Uri.parse(text) }.getOrNull()
                val pastedData = when {
                    uri != null && uri.scheme.equals("grow", ignoreCase = true) ->
                        "https://login.growtopiagame.com" + (uri.path ?: "") + "\n" +
                            (uri.getQueryParameter("info") ?: "") + "\n" + (uri.getQueryParameter("token") ?: "")
                    text.contains("/validate/") -> text + "\n\n"
                    text.contains("token=") -> Uri.decode(
                        text.substringAfter("token=").substringBefore('&').substringBefore('#')
                            .substringBefore('"').substringBefore('<').substringBefore(' '))
                    else -> null
                }
                if (!pastedData.isNullOrEmpty()) {
                    completeGoogleRedirectToken(pastedData)
                } else {
                    message("That does not look like a sign-in result link — finish the sign-in in the browser, then paste the link it lands on")
                }
            }, spaced(8))

            fun syncMode(pos: Int) {
                growIdBox.visibility = if (pos == 0) View.VISIBLE else View.GONE
                secretBox.visibility = if (pos == 0 || pos == 2) View.VISIBLE else View.GONE
                googleBox.visibility = if (pos == 1) View.VISIBLE else View.GONE
                secretLabel.text = if (pos == 0) "Password" else "ltoken"
            }
            syncMode(initialMode)
            login.onItemSelectedListener = object : AdapterView.OnItemSelectedListener {
                override fun onItemSelected(parent: AdapterView<*>?, view: View?, position: Int, id: Long) = syncMode(position)
                override fun onNothingSelected(parent: AdapterView<*>?) {}
            }

            val buildData: () -> VaultData? = {
                val mode = login.selectedItemPosition
                val kind = if (mode == 0) "growid" else "ltoken"
                val credential = when (mode) {
                    1 -> if (capturedGoogleToken.isNotEmpty()) capturedGoogleToken
                    else if (old?.loginType == "ltoken") old.secret
                    else ""
                    else -> {
                        val input = secret.text.toString()
                        if (input.isEmpty() && old?.loginType == kind) old.secret else input
                    }
                }
                require(mode != 1 || credential.isNotEmpty()) { "Complete Sign in with Google first" }
                val botName = name.text.toString().trim().ifEmpty {
                    when (mode) {
                        1 -> googleAccountName.ifEmpty { googleEmail.text.toString().trim() }.ifEmpty { "google_bot" }
                        2 -> "token_bot"
                        else -> loginId.text.toString().trim()
                    }
                }
                val rid = if (mode == 1 && googleRid.isNotEmpty()) googleRid else old?.rid ?: ""
                val mac = if (mode == 1 && googleMac.isNotEmpty()) googleMac else old?.mac ?: ""
                val wk = if (mode == 1 && googleWk.isNotEmpty()) googleWk else old?.wk ?: ""
                val record = BotRecord(old?.id ?: VaultStore.id(), botName, kind,
                    if (kind == "growid") loginId.text.toString().trim() else "", credential,
                    if (proxy.selectedItemPosition == 0) null else data.proxies[proxy.selectedItemPosition - 1].id,
                    rid, mac, wk, old?.autoCollect ?: false,
                    old?.collectRange ?: 5, old?.ignoreGems ?: false, old?.ignoreEssences ?: false,
                    old?.collectBlacklist ?: emptyList(), serverOverride.text.toString().trim(),
                    source = if (mode == 1 && (formGoogleCaptured || capturedGoogleToken.isNotEmpty())) "google" else old?.source ?: "")
                data.copy(bots = data.bots.filterNot { it.id == old?.id } + record)
            }
            buildData
        }
    }
    // Bulk ltoken import: one token per line, optionally "name|token".
    // Duplicates (against the fleet and inside the paste) are skipped, and
    // the whole batch lands in one vault save.
    private fun bulkLtokenForm() {
        val fields = vertical().apply { setPadding(dp(22), 0, dp(22), dp(10)) }
        fields.addView(text("Paste ltokens below — one per line. Prefix a line with name| to give that bot a name. Tokens already saved are skipped.", 13f, muted))
        val tokens = android.widget.EditText(this).apply {
            hint = "ltoken-1\nname2|ltoken-2\nltoken-3"
            setTextColor(this@MainActivity.foreground); setHintTextColor(muted)
            textSize = 14f; minLines = 6; gravity = Gravity.TOP
            setPadding(dp(12), dp(10), dp(12), dp(10))
            background = shape(surface, 10, border)
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            importantForAutofill = View.IMPORTANT_FOR_AUTOFILL_NO
        }
        fields.addView(tokens, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(10) })
        fields.addView(text("Imported bots use ltoken login on a direct connection; set a proxy later via Edit.", 12f, muted).apply { setPadding(0, dp(8), 0, 0) })
        val scroll = ScrollView(this).apply { isFillViewport = false; addView(fields) }
        val dialog = dialogBuilder("Add bulk ltoken").setView(scroll).setNegativeButton("Cancel", null)
            .setPositiveButton("Add bots", null).create()
        dialog.setOnShowListener {
            dialog.getButton(DialogInterface.BUTTON_POSITIVE).setOnClickListener {
                val current = fleet
                if (current == null) { message("Bot list is not loaded yet"); return@setOnClickListener }
                val seen = current.bots.map { it.secret }.toMutableSet()
                val usedNames = current.bots.map { it.name }.toMutableSet()
                val records = mutableListOf<BotRecord>()
                var skipped = 0
                for (line in tokens.text.toString().lines()) {
                    val trimmed = line.trim()
                    if (trimmed.isEmpty()) continue
                    val split = trimmed.split('|', limit = 2)
                    val wishName = if (split.size == 2) split[0].trim() else ""
                    val token = if (split.size == 2) split[1].trim() else trimmed
                    if (token.isEmpty() || token.length > 8192 || token.any { it.isWhitespace() } || !seen.add(token)) {
                        skipped++; continue
                    }
                    val base = (wishName.ifEmpty { "token_bot" }).take(110)
                    var name = base
                    var suffix = 2
                    while (name in usedNames) { name = "$base $suffix"; suffix++ }
                    usedNames.add(name)
                    records.add(BotRecord(VaultStore.id(), name, "ltoken", "", token, null))
                }
                if (records.isEmpty()) {
                    message(if (skipped > 0) "No new valid ltokens in that list ($skipped skipped)" else "Paste at least one ltoken")
                    return@setOnClickListener
                }
                if (current.bots.size + records.size > 1000) {
                    message("Bot list is full (1000 bots max)")
                    return@setOnClickListener
                }
                dialog.getButton(DialogInterface.BUTTON_POSITIVE).isEnabled = false
                saving = true
                vaultExecutor.execute {
                    val added = runCatching {
                        val latest = vault.load()
                        val known = latest.bots.map { it.secret }.toSet()
                        val fresh = records.filter { it.secret !in known && it.secret.isNotBlank() }
                        vault.save(latest.copy(bots = latest.bots + fresh))
                        fresh.size
                    }.getOrDefault(-1)
                    val updated = runCatching { vault.load() }.getOrNull()
                    runOnUiThread { if (!isDestroyed) {
                        saving = false; if (updated != null) fleet = updated
                        if (added >= 0) {
                            dialog.dismiss()
                            message("Added $added ltoken bot(s)" + if (skipped > 0) " · $skipped skipped" else "")
                        } else {
                            dialog.getButton(DialogInterface.BUTTON_POSITIVE).isEnabled = true
                            message("Could not save those ltokens")
                        }
                        if (selected == 0 && detailBotId == null) renderPage(false)
                    } }
                }
            }
        }
        dialog.show()
    }

    private data class ParsedProxy(val host: String, val port: Int, val user: String, val pass: String)

    // One proxy per line: host:port[:user[:password]] (password may contain
    // colons), or a socks5://[user:password@]host:port URL — the same shapes
    // the desktop pool import accepts. Blank lines and #-comments are
    // skipped; duplicates against the fleet and inside the paste are too.
    private fun parseProxyLine(raw: String): ParsedProxy? {
        var line = raw.trim()
        if (line.isEmpty() || line.startsWith("#")) return null
        if (line.startsWith("socks5://", ignoreCase = true)) {
            line = line.substring(9)
            val at = line.lastIndexOf('@')
            if (at >= 0) {
                val credentials = line.substring(0, at)
                val separator = credentials.indexOf(':')
                if (separator < 0) return null
                line = line.substring(at + 1) + ":" + credentials.substring(0, separator) +
                    ":" + credentials.substring(separator + 1)
            }
        }
        val parts = line.split(":")
        if (parts.size < 2) return null
        val host = parts[0].trim()
        val port = parts[1].trim().toIntOrNull() ?: return null
        val user = if (parts.size >= 3) parts[2].trim() else ""
        val pass = if (parts.size >= 4) parts.drop(3).joinToString(":").trim() else ""
        if (host.isEmpty() || host.length > 253 || host.any { it.isWhitespace() || it == '/' }) return null
        if (port !in 1..65535) return null
        if (pass.isNotEmpty() && user.isEmpty()) return null
        if (user.toByteArray(Charsets.UTF_8).size > 255 || pass.toByteArray(Charsets.UTF_8).size > 255) return null
        return ParsedProxy(host, port, user, pass)
    }

    private fun pickProxyFile() {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
        }
        try { startActivityForResult(intent, 4102) }
        catch (_: RuntimeException) { message("No file picker available") }
    }

    // Bulk proxy import: paste lines or load a .txt file (proxy.txt), then
    // one vault save for the whole batch — no more typing proxies one by one.
    private fun bulkProxyForm() {
        val fields = vertical().apply { setPadding(dp(22), 0, dp(22), dp(10)) }
        fields.addView(text("One proxy per line: host:port, host:port:user:password, or socks5://user:password@host:port. Blank lines and #-comments are skipped; duplicates are too.", 13f, muted))
        fields.addView(action("Choose .txt file…") { pickProxyFile() }, spaced(10))
        val proxies = android.widget.EditText(this).apply {
            hint = "198.51.100.10:1080\n198.51.100.11:1080:alice:secret\nsocks5://bob:hunter2@198.51.100.12:1080"
            setTextColor(this@MainActivity.foreground); setHintTextColor(muted)
            textSize = 14f; minLines = 6; gravity = Gravity.TOP
            setPadding(dp(12), dp(10), dp(12), dp(10))
            background = shape(surface, 10, border)
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
        }
        bulkProxyField = proxies
        fields.addView(proxies, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(10) })
        val scroll = ScrollView(this).apply { isFillViewport = false; addView(fields) }
        val dialog = dialogBuilder("Bulk import proxies").setView(scroll).setNegativeButton("Cancel", null)
            .setPositiveButton("Import proxies", null).create()
        dialog.setOnShowListener {
            dialog.getButton(DialogInterface.BUTTON_POSITIVE).setOnClickListener {
                val current = fleet
                if (current == null) { message("Proxy list is not loaded yet"); return@setOnClickListener }
                fun key(host: String, port: Int, user: String) = host.lowercase() + ":" + port + ":" + user
                val seen = current.proxies.map { key(it.host, it.port, it.username) }.toMutableSet()
                val parsed = mutableListOf<ParsedProxy>()
                var skipped = 0
                for (line in proxies.text.toString().lines()) {
                    if (line.isBlank()) continue
                    val candidate = parseProxyLine(line)
                    if (candidate == null || !seen.add(key(candidate.host, candidate.port, candidate.user))) {
                        skipped++; continue
                    }
                    parsed.add(candidate)
                }
                if (parsed.isEmpty()) {
                    message(if (skipped > 0) "No new valid proxies in that list ($skipped skipped)" else "Paste or load at least one proxy")
                    return@setOnClickListener
                }
                if (current.proxies.size + parsed.size > 1000) {
                    message("Proxy list is full (1000 max)")
                    return@setOnClickListener
                }
                dialog.getButton(DialogInterface.BUTTON_POSITIVE).isEnabled = false
                saving = true
                vaultExecutor.execute {
                    val added = runCatching {
                        val latest = vault.load()
                        val known = latest.proxies.map { key(it.host, it.port, it.username) }.toSet()
                        val fresh = parsed.filter { key(it.host, it.port, it.user) !in known }
                        val records = fresh.map {
                            ProxyRecord(VaultStore.id(), (it.host + ":" + it.port).take(128), it.host, it.port, it.user, it.pass)
                        }
                        vault.save(latest.copy(proxies = latest.proxies + records))
                        records.size
                    }.getOrDefault(-1)
                    val updated = runCatching { vault.load() }.getOrNull()
                    runOnUiThread { if (!isDestroyed) {
                        saving = false; if (updated != null) fleet = updated
                        bulkProxyField = null
                        if (added >= 0) {
                            dialog.dismiss()
                            message("Imported $added proxy(ies)" + if (skipped > 0) " · $skipped skipped" else "")
                        } else {
                            dialog.getButton(DialogInterface.BUTTON_POSITIVE).isEnabled = true
                            message("Could not save those proxies")
                        }
                        if (selected == 5) renderPage(false)
                    } }
                }
            }
        }
        dialog.setOnDismissListener { bulkProxyField = null }
        dialog.show()
    }

    private fun proxyForm(old: ProxyRecord?) {
        val data = fleet ?: return
        form(if (old == null) "Add proxy" else "Edit proxy") { fields ->
            val name = formField(fields, "Proxy name", old?.name ?: "")
            val host = formField(fields, "Host", old?.host ?: "", hint = "Host or IP address")
            val port = formField(fields, "Port", old?.port?.toString() ?: "", numeric = true)
            val username = formField(fields, "Username (optional)", old?.username ?: "")
            val password = formField(fields, "Password (optional)", secret = true, hint = if (old == null) "Optional" else "Leave blank to keep existing")
            val clearPassword = if (!old?.password.isNullOrEmpty()) CheckBox(this).apply {
                text = "Remove saved password"; setTextColor(this@MainActivity.foreground); minHeight = dp(48)
                fields.addView(this)
            } else null
            val buildData: () -> VaultData? = {
                val input = password.text.toString()
                val passwordValue = when {
                    clearPassword?.isChecked == true -> ""
                    input.isNotEmpty() -> input
                    username.text.isEmpty() -> ""
                    else -> old?.password ?: ""
                }
                val record = ProxyRecord(old?.id ?: VaultStore.id(), name.text.toString().trim(), host.text.toString().trim(),
                    port.text.toString().toIntOrNull() ?: 0, username.text.toString(), passwordValue)
                data.copy(proxies = data.proxies.filterNot { it.id == old?.id } + record)
            }
            buildData
        }
    }
    private fun confirmRemoveBot(bot: BotRecord) {
        dialogBuilder("Remove bot?").setMessage("Remove ${bot.name} and its saved credentials from this device?")
            .setNegativeButton("Cancel", null).setPositiveButton("Remove") { _, _ ->
                val data = fleet ?: return@setPositiveButton
                saveFleet(data.copy(bots = data.bots.filterNot { it.id == bot.id })) { ok ->
                    if (!ok) dialogBuilder("Could not remove bot").setMessage("No saved data was changed.").setPositiveButton("OK", null).show()
                }
            }.show()
    }
    private fun confirmRemoveProxy(proxy: ProxyRecord) {
        val data = fleet ?: return
        if (data.bots.any { it.proxyId == proxy.id }) {
            dialogBuilder("Proxy in use").setMessage("Reassign the bots using ${proxy.name} before removing it.")
                .setPositiveButton("OK", null).show(); return
        }
        dialogBuilder("Remove proxy?").setMessage("Remove ${proxy.name} and its saved credentials from this device?")
            .setNegativeButton("Cancel", null).setPositiveButton("Remove") { _, _ ->
                val current = fleet ?: return@setPositiveButton
                saveFleet(current.copy(proxies = current.proxies.filterNot { it.id == proxy.id })) { ok ->
                    if (!ok) dialogBuilder("Could not remove proxy").setMessage("No saved data was changed.").setPositiveButton("OK", null).show()
                }
            }.show()
    }
    private fun settingsPage() {
        if (BuildConfig.LOGIN_PROBE) {
            val license = card()
            license.addView(text("License", 18f, foreground, true))
            val status = when (val state = LicenseRuntime.state) {
                is LicenseResult.Available -> {
                    val edition = BotSessions.licenseEdition().replaceFirstChar { it.uppercase() }
                    val base = if (state.offlineGrace) "Active; offline grace" else "Active"
                    if (edition.isEmpty()) base else "$base · $edition"
                }
                is LicenseResult.Failed -> when {
                    state.detail.isNotBlank() -> state.detail
                    state.reason == LicenseResult.Reason.STORAGE -> "Activated, but it could not be saved on this device"
                    state.reason == LicenseResult.Reason.INVALID_INPUT -> "License code or server URL is invalid"
                    state.reason == LicenseResult.Reason.UNAVAILABLE -> "Native license engine is unavailable"
                    state.code == 0 -> "License server did not return a usable envelope"
                    else -> "Activation unavailable; code ${state.code}"
                }
                LicenseResult.NeedsActivation -> "Activation required"
            }
            license.addView(text(status, 14f, muted).apply { setPadding(0, dp(8), 0, 0) })
            license.addView(action("Activate license") { licenseForm() }, spaced(12))
            content.addView(license, spaced(24))
        }
        // Background execution: bots keep running only while the process
        // stays important, which on aggressive OEM builds (ColorOS) also
        // needs the battery/autostart exemptions below.
        val backgroundCard = card()
        backgroundCard.addView(text("Background running", 18f, foreground, true))
        val ignoringBattery = try {
            getSystemService(android.os.PowerManager::class.java)?.isIgnoringBatteryOptimizations(packageName) == true
        } catch (_: RuntimeException) { false }
        backgroundCard.addView(text(if (ignoringBattery)
            "Battery optimization is off for Zephyr — bot sessions can keep running when the app leaves the screen."
        else
            "Battery optimization is still on. Android or the phone maker may freeze or kill bot sessions when Zephyr leaves the screen.",
            13f, muted).apply { setPadding(0, dp(6), 0, 0) })
        backgroundCard.addView(text("Oppo/ColorOS: enable Autostart + Battery \"No restrictions\" and lock Zephyr in Recents. Home keeps bots running; don't swipe it away.",
            13f, muted).apply { setPadding(0, dp(6), 0, 0); setLineSpacing(dp(2).toFloat(), 1f) })
        val backgroundButtons = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        backgroundButtons.addView(action("Battery settings") {
            val opened = try {
                startActivity(Intent(android.provider.Settings.ACTION_REQUEST_IGNORE_BATTERY_OPTIMIZATIONS,
                    Uri.parse("package:$packageName")))
                true
            } catch (_: RuntimeException) {
                try {
                    startActivity(Intent(android.provider.Settings.ACTION_IGNORE_BATTERY_OPTIMIZATION_SETTINGS))
                    true
                } catch (_: RuntimeException) { false }
            }
            if (!opened) message("Could not open battery settings")
        }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(6) })
        backgroundButtons.addView(action("App info") {
            try {
                startActivity(Intent(android.provider.Settings.ACTION_APPLICATION_DETAILS_SETTINGS,
                    Uri.parse("package:$packageName")))
            } catch (_: RuntimeException) { message("Could not open app info") }
        }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(6) })
        backgroundCard.addView(backgroundButtons, spaced(10))
        content.addView(backgroundCard, spaced(24))
        // Floating panel: watch and drive the fleet from inside Growtopia.
        // Needs the draw-over-apps permission; without it the button explains
        // and opens the system toggle instead of failing silently.
        val popupCard = card()
        popupCard.addView(text("Popup controls", 18f, foreground, true))
        popupCard.addView(text("Floating panel: watch and drive the fleet from inside Growtopia.", 13f, muted).apply { setPadding(0, dp(6), 0, 0) })
        popupCard.addView(action(if (OverlayController.running) "Hide popup controls" else "Show popup controls") {
            if (OverlayController.running) {
                OverlayController.stop(applicationContext)
            } else if (!OverlayController.canDraw(applicationContext)) {
                message("Allow Zephyr to draw over other apps first")
                runCatching { startActivity(OverlayController.permissionIntent(applicationContext)) }
                return@action
            } else {
                OverlayController.start(applicationContext)
                message("Popup controls shown")
            }
            // The service sets `running` from its own onCreate; re-render a
            // beat later so the label flips instead of racing the start.
            Handler(android.os.Looper.getMainLooper()).postDelayed({ if (!isDestroyed) renderPage(false) }, 600)
        }, spaced(12))
        content.addView(popupCard, spaced(24))
        val card = vertical().apply { setPadding(dp(18), dp(18), dp(18), dp(18)); background = shape(surface, 16, border) }
        card.addView(text("Appearance", 18f, foreground, true))
        card.addView(text("Choose a Zephyr theme", 13f, muted).apply { setPadding(0, dp(6), 0, dp(14)) })
        themes.entries.chunked(3).forEach { row ->
            val line = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            row.forEach { (name, tone) ->
                val selectedTheme = themeName == name
                val choiceInk = if (selectedTheme) foreground else muted
                val choice = LinearLayout(this).apply {
                    orientation = LinearLayout.HORIZONTAL
                    gravity = Gravity.CENTER; minimumHeight = dp(48)
                    background = shape(this@MainActivity.background, 10, if (selectedTheme) tone else border)
                    contentDescription = "$name theme" + if (selectedTheme) ", selected" else ""
                    setOnClickListener { themeName = name; getPreferences(MODE_PRIVATE).edit().putString("theme", name).apply(); render() }
                    addView(text(name, 13f, choiceInk, selectedTheme))
                    if (selectedTheme) {
                        addView(ImageView(this@MainActivity).apply {
                            setImageResource(R.drawable.ic_check)
                            scaleType = ImageView.ScaleType.FIT_CENTER
                            imageTintList = ColorStateList.valueOf(choiceInk)
                        }, LinearLayout.LayoutParams(dp(16), dp(16)).apply { marginStart = dp(4) })
                    }
                }
                val params = LinearLayout.LayoutParams(0, -2, 1f).apply { setMargins(dp(3), dp(3), dp(3), dp(3)) }
                line.addView(choice, params)
            }
            card.addView(line)
        }
        content.addView(card, spaced(top = 24))
        val info = vertical().apply { setPadding(dp(18), dp(18), dp(18), dp(18)); background = shape(surface, 16, border) }
        info.addView(text("About this build", 18f, foreground, true))
        info.addView(text("Android preview · Native engine port in progress", 13f, muted).apply { setPadding(0, dp(8), 0, 0) })
        content.addView(info, spaced(top = 12))
        content.addView(text("Version ${BuildConfig.VERSION_NAME} · Build ${BuildConfig.VERSION_CODE}", 12f, muted).apply {
            gravity = Gravity.CENTER
        }, LinearLayout.LayoutParams(-1, -2).apply { topMargin = dp(16) })
    }
    // ---- Console ----------------------------------------------------------
    // Mirrors src/UI/Panels/ConsolePanel.cpp: Pause freezes the view while the
    // native ring keeps collecting, Clear removes only the filtered bot's
    // lines, the same predicate feeds the list, Copy and Export, and auto
    // scroll turns itself off when the user scrolls up.
    private fun consolePage() {
        consoleHost.removeAllViews()
        val column = vertical().apply {
            setBackgroundColor(this@MainActivity.background)
            setPadding(dp(16), dp(12), dp(16), 0)
        }
        consoleHost.addView(column, FrameLayout.LayoutParams(-1, -1))

        val titleRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL
        }
        val titles = vertical()
        titles.addView(text("Console", 26f, foreground, true))
        titles.addView(text(pages[3].subtitle, 13f, muted).apply { setPadding(0, dp(2), 0, 0) })
        titleRow.addView(titles, LinearLayout.LayoutParams(0, -2, 1f))
        titleRow.addView(text("LIVE", 10f, accent, true).apply {
            letterSpacing = .1f
            setPadding(dp(10), dp(5), dp(10), dp(5))
            background = shape(surface, 20, border)
        })
        column.addView(titleRow)

        val actions = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val pause = consoleAction(if (consolePaused) "Resume" else "Pause", consolePaused) {
            consolePaused = !consolePaused
            if (!consolePaused) {
                consoleAutoScroll = true
                consoleUnseen = 0
                refreshConsole()
            }
            updateConsoleStatus()
        }.also { consolePauseButton = it }
        actions.addView(pause, consoleSlot(0))
        actions.addView(consoleAction("Clear") { clearConsole() }, consoleSlot(dp(6)))
        actions.addView(consoleAction("Copy") { copyConsole() }, consoleSlot(dp(6)))
        actions.addView(consoleAction("Export") { exportConsole() }, consoleSlot(dp(6)))
        column.addView(actions, spaced(12))

        val filters = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val source = consoleChoice(consoleSourceLabel()) { chooseConsoleSource() }
            .also { consoleSourceButton = it }
        filters.addView(source, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(6) })
        val bot = consoleChoice(consoleBotLabel()) { chooseConsoleBot() }
            .also { consoleBotButton = it }
        filters.addView(bot, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(6) })
        column.addView(filters, spaced(8))

        val search = EditText(this).apply {
            setSingleLine(true)
            hint = "Search messages"
            setTextColor(this@MainActivity.foreground); setHintTextColor(muted)
            textSize = 14f; minHeight = dp(44)
            setPadding(dp(12), 0, dp(12), 0)
            background = shape(surface, 10, border)
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            setText(consoleQuery)
            addTextChangedListener(object : TextWatcher {
                override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
                override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
                override fun afterTextChanged(s: Editable?) {
                    val next = s?.toString().orEmpty()
                    if (next != consoleQuery) {
                        consoleQuery = next
                        consoleUnseen = 0
                        rebuildConsoleVisible(consoleAutoScroll)
                    }
                }
            })
        }
        column.addView(search, spaced(8))

        val statusRow = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL
            setPadding(0, dp(10), 0, dp(8))
        }
        val countView = text("", 12f, muted).also { consoleCount = it }
        statusRow.addView(countView, LinearLayout.LayoutParams(0, -2, 1f))
        val auto = consoleAction("Auto", consoleAutoScroll) {
            consoleAutoScroll = !consoleAutoScroll
            if (consoleAutoScroll) {
                consoleUnseen = 0
                scrollConsoleToBottom()
            }
            updateConsoleStatus()
        }.also { consoleAutoButton = it; it.isSelected = consoleAutoScroll }
        setStartIcon(auto, if (consoleAutoScroll) R.drawable.ic_check else null, 14, auto.currentTextColor)
        statusRow.addView(auto, LinearLayout.LayoutParams(-2, -2))
        val jump = consoleAction("Jump to latest", true) {
            consoleAutoScroll = true
            consoleUnseen = 0
            updateConsoleStatus()
            scrollConsoleToBottom()
        }.apply { visibility = View.GONE }
        consoleJumpButton = jump
        // The Jump pill floats over the list's bottom-end corner (added to
        // listHost below) instead of taking a row in the status bar, where it
        // read as overlapping the first log line.
        column.addView(statusRow)

        val listHost = FrameLayout(this)
        val list = ListView(this).apply {
            divider = null; dividerHeight = 0
            isVerticalScrollBarEnabled = true
            setBackgroundColor(this@MainActivity.background)
            clipToPadding = false
            setPadding(0, 0, 0, dp(6))
        }
        consoleList = list
        val adapter = ConsoleAdapter().also { consoleAdapter = it }
        list.adapter = adapter
        list.setOnScrollListener(object : AbsListView.OnScrollListener {
            override fun onScroll(view: AbsListView, firstVisibleItem: Int,
                                  visibleItemCount: Int, totalItemCount: Int) {
                if (consoleScrollSuppressed || totalItemCount == 0 || !consoleAutoScroll) return
                // PC behaviour: scrolling up parks the follow mode, which is
                // what makes the Jump button meaningful instead of decorative.
                if (firstVisibleItem + visibleItemCount < totalItemCount - 1) {
                    consoleAutoScroll = false
                    updateConsoleStatus()
                }
            }
            override fun onScrollStateChanged(view: AbsListView, scrollState: Int) {}
        })
        listHost.addView(list, FrameLayout.LayoutParams(-1, -1))
        val empty = text("No lines to show", 14f, muted).apply {
            gravity = Gravity.CENTER
            visibility = if (consoleFiltered.isEmpty()) View.VISIBLE else View.GONE
        }
        consoleEmpty = empty
        listHost.addView(empty, FrameLayout.LayoutParams(-1, -1))
        listHost.addView(jump, FrameLayout.LayoutParams(-2, -2, Gravity.BOTTOM or Gravity.END).apply {
            marginEnd = dp(12); bottomMargin = dp(12)
        })
        column.addView(listHost, LinearLayout.LayoutParams(-1, 0, 1f))

        updateConsoleFilterLabels()
        rebuildConsoleVisible(false)
        statusHandler.removeCallbacks(consoleTick)
        statusHandler.post(consoleTick)
    }

    private fun consoleAction(label: String, primary: Boolean = false,
                              onClick: () -> Unit): TextView =
        text(label, 13f, if (primary) (if (light) Color.WHITE else background) else foreground, true).apply {
            gravity = Gravity.CENTER; minHeight = dp(42)
            setPadding(dp(8), dp(4), dp(8), dp(4))
            background = shape(if (primary) accent else surface, 10,
                if (primary) Color.TRANSPARENT else border)
            setOnClickListener { onClick() }
        }
    private fun consoleChoice(label: String, onClick: () -> Unit): TextView =
        text(label, 13f, foreground, true).apply {
            gravity = Gravity.CENTER; minHeight = dp(42)
            setPadding(dp(10), dp(4), dp(10), dp(4))
            background = shape(surface, 10, border)
            setEndIcon(this, R.drawable.ic_chevron_down, 14, this@MainActivity.foreground)
            setOnClickListener { onClick() }
        }
    private fun consoleSlot(start: Int) =
        LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = start }
    private fun consoleSourceLabel() =
        listOf("All sources", "Script", "Growtopia", "Application")[consoleSource.coerceIn(0, 3)]
    private fun consoleBotLabel(): String {
        if (consoleBotFilter == 0) return "All bots"
        val name = consoleBotNames[consoleBotFilter] ?: "bot"
        return "#$consoleBotFilter $name"
    }
    private fun updateConsoleFilterLabels() {
        consoleSourceButton?.text = consoleSourceLabel()
        consoleBotButton?.text = consoleBotLabel()
    }
    private fun chooseConsoleSource() {
        val labels = listOf("All sources", "Script", "Growtopia", "Application")
        dialogBuilder("Source")
            .setSingleChoiceItems(labels.toTypedArray(), consoleSource) { dialog, which ->
                consoleSource = which
                updateConsoleFilterLabels()
                rebuildConsoleVisible(consoleAutoScroll)
                dialog.dismiss()
            }
            .setNegativeButton("Cancel", null).show()
    }
    private fun chooseConsoleBot() {
        val labels = consoleBotLabels()
        dialogBuilder("Show only one bot")
            .setSingleChoiceItems(labels.toTypedArray(), consoleBotSelection()) { dialog, which ->
                consoleBotFilter = if (which == 0) 0 else
                    (consoleBotNames.keys.sorted().getOrNull(which - 1) ?: 0)
                consoleAutoScroll = true
                consoleUnseen = 0
                updateConsoleFilterLabels()
                rebuildConsoleVisible(true)
                dialog.dismiss()
            }
            .setNegativeButton("Cancel", null).show()
    }
    private fun consoleBotLabels(): List<String> {
        val labels = mutableListOf("All bots")
        consoleBotNames.entries.sortedBy { it.key }.forEach { (id, name) ->
            labels.add("#$id ${name.ifEmpty { "bot" }}")
        }
        return labels
    }
    private fun consoleBotSelection(): Int {
        if (consoleBotFilter == 0) return 0
        val index = consoleBotNames.keys.sorted().indexOf(consoleBotFilter)
        return if (index < 0) 0 else index + 1
    }
    private fun collectConsoleBots() {
        for (line in consoleLines) {
            if (line.botId == 0) continue
            consoleBotNames[line.botId] = line.botName.ifEmpty { "bot" }
        }
        updateConsoleFilterLabels()
    }
    private fun refreshConsole() {
        if (selected != 3) return
        if (consolePaused) { updateConsoleStatus(); return }
        if (consoleFetching) return
        consoleFetching = true
        val since = consoleLastSeq
        val generation = consoleGeneration
        consoleExecutor.execute {
            val raw = runCatching { NativeLogin.nativeLogs(since) }.getOrNull()
            val parsed = raw?.mapNotNull { parseConsoleLine(it) } ?: emptyList()
            runOnUiThread {
                consoleFetching = false
                if (isDestroyed) return@runOnUiThread
                // A Clear that landed while this call was in flight wins: its
                // lines are already gone from the ring, so replaying the copy
                // would resurrect exactly what the user removed.
                if (generation != consoleGeneration) {
                    updateConsoleStatus()
                    return@runOnUiThread
                }
                if (parsed.isNotEmpty()) {
                    consoleLines.addAll(parsed)
                    if (consoleLines.size > consoleMaxLines) {
                        consoleLines.subList(0, consoleLines.size - consoleMaxLines).clear()
                    }
                    consoleLastSeq = parsed.last().seq
                    collectConsoleBots()
                    if (!consoleAutoScroll) consoleUnseen += parsed.size
                    rebuildConsoleVisible(consoleAutoScroll)
                } else {
                    updateConsoleStatus()
                }
            }
        }
    }
    private fun parseConsoleLine(raw: String): LogLine? {
        val parts = raw.split('\u001f', limit = 6)
        if (parts.size != 6) return null
        val seq = parts[0].toLongOrNull() ?: return null
        val level = parts[1].toIntOrNull() ?: 2
        val botId = parts[3].toIntOrNull() ?: 0
        return LogLine(seq, level, parts[2], botId, parts[4], parts[5])
    }
    private fun rebuildConsoleVisible(follow: Boolean) {
        val query = consoleQuery.trim()
        consoleFiltered = if (query.isEmpty() && consoleBotFilter == 0 && consoleSource == 0) {
            consoleLines
        } else {
            consoleLines.filter { line ->
                (consoleBotFilter == 0 || line.botId == consoleBotFilter) &&
                    (consoleSource == 0 || consoleSourceOf(line.subsystem) == consoleSource) &&
                    (query.isEmpty() || colorStripped(line.message).contains(query))
            }
        }
        consoleAdapter?.notifyDataSetChanged()
        updateConsoleStatus()
        if (follow) {
            consoleUnseen = 0
            scrollConsoleToBottom()
        }
    }
    private fun updateConsoleStatus() {
        val total = consoleLines.size
        val shown = consoleFiltered.size
        val pending = if (consolePaused) {
            runCatching { NativeLogin.nativeLogPending(consoleLastSeq) }.getOrDefault(0)
        } else 0
        val status = when {
            consolePaused -> "Paused — $total buffered" + if (pending > 0) ", $pending unseen" else ""
            shown != total -> "$shown of $total records"
            total == 1 -> "1 record"
            else -> "$total records"
        }
        consoleCount?.apply {
            text = status
            setTextColor(if (consolePaused) warningInk else muted)
        }
        val pause = consolePauseButton
        if (pause != null && pause.isSelected != consolePaused) {
            pause.isSelected = consolePaused
            pause.text = if (consolePaused) "Resume" else "Pause"
            pause.setTextColor(if (consolePaused) (if (light) Color.WHITE else background) else foreground)
            pause.background = shape(if (consolePaused) accent else surface, 10,
                if (consolePaused) Color.TRANSPARENT else border)
        }
        consoleJumpButton?.visibility =
            if (!consolePaused && (!consoleAutoScroll || consoleUnseen > 0)) View.VISIBLE else View.GONE
        (consoleJumpButton as? TextView)?.text =
            if (consoleUnseen > 0) "Jump ($consoleUnseen)" else "Jump to latest"
        consoleEmpty?.visibility = if (shown == 0) View.VISIBLE else View.GONE
        val auto = consoleAutoButton
        if (auto != null && auto.isSelected != consoleAutoScroll) {
            auto.isSelected = consoleAutoScroll
            auto.text = "Auto"
            auto.setTextColor(if (consoleAutoScroll) (if (light) Color.WHITE else background) else foreground)
            auto.background = shape(if (consoleAutoScroll) accent else surface, 10,
                if (consoleAutoScroll) Color.TRANSPARENT else border)
            setStartIcon(auto, if (consoleAutoScroll) R.drawable.ic_check else null, 14, auto.currentTextColor)
        }
    }
    private fun scrollConsoleToBottom() {
        val list = consoleList ?: return
        val adapter = consoleAdapter ?: return
        if (adapter.count == 0) return
        consoleScrollSuppressed = true
        list.post {
            list.setSelection(adapter.count - 1)
            list.postDelayed({ consoleScrollSuppressed = false }, 120)
        }
    }
    private fun clearConsole() {
        consoleGeneration++
        consoleUnseen = 0
        if (consoleBotFilter == 0) {
            consoleLines.clear()
            consoleLastSeq = runCatching {
                NativeLogin.nativeClearLogs()
                NativeLogin.nativeLogSeq()
            }.getOrDefault(consoleLastSeq)
        } else {
            val removed = consoleBotFilter
            consoleLines.removeAll { it.botId == removed }
            runCatching { NativeLogin.nativeClearLogsForBot(removed) }
        }
        rebuildConsoleVisible(true)
    }
    private fun consoleVisibleText(): String {
        val out = StringBuilder()
        consoleFiltered.forEach { line ->
            if (line.botId != 0) {
                out.append("[#").append(line.botId).append(' ')
                    .append(line.botName.ifEmpty { "bot" }).append("] ")
            }
            if (line.subsystem.isNotEmpty()) out.append(line.subsystem).append(' ')
            out.append(colorStripped(line.message)).append('\n')
        }
        return out.toString()
    }
    private fun copyConsole() {
        val text = consoleVisibleText()
        if (text.isEmpty()) { message("No lines to copy"); return }
        val clipboard = getSystemService(Context.CLIPBOARD_SERVICE) as ClipboardManager
        clipboard.setPrimaryClip(ClipData.newPlainText("Zephyr console", text))
        message("Copied ${consoleFiltered.size} line" + if (consoleFiltered.size == 1) "" else "s")
    }
    private fun exportConsole() {
        val text = consoleVisibleText()
        if (text.isEmpty()) { message("No lines to export"); return }
        val count = consoleFiltered.size
        consoleExecutor.execute {
            val result = runCatching {
                val dir = File(filesDir, "logs"); dir.mkdirs()
                val file = File(dir, "console-export.txt")
                file.writeText(text)
                file
            }
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                result.onSuccess { message("Exported $count lines to ${it.absolutePath}") }
                    .onFailure { message("Could not export the console") }
            }
        }
    }
    private fun consoleSourceOf(subsystem: String): Int = when {
        subsystem == "script" || subsystem.startsWith("script.") ||
            subsystem.startsWith("scripting.") -> 1
        subsystem == "game" -> 2
        else -> 3
    }
    private fun severityInk(level: Int): Int = when (level) {
        0, 1 -> muted
        3 -> warningInk
        4, 5 -> errorInk
        else -> foreground
    }
    private val warningInk: Int get() = color(if (light) "#A04412" else "#E8BE74")
    private val errorInk: Int get() = color(if (light) "#B62545" else "#FF8790")
    private fun botInk(botId: Int): Int {
        // Port of ConsolePanel::botColor: a golden-ratio hue step, so adjacent
        // ids are far apart on the wheel and a rename cannot change the colour.
        val hue = ((botId * 0.61803398875f) % 1f) * 6f
        val sector = hue.toInt()
        val fraction = hue - sector
        val lo = 0.62f
        val hi = 0.86f
        fun lerp(a: Float, b: Float) = a + (b - a) * fraction
        val channels = when (sector) {
            0 -> Triple(hi, lerp(lo, hi), lo)
            1 -> Triple(lerp(hi, lo), hi, lo)
            2 -> Triple(lo, hi, lerp(lo, hi))
            3 -> Triple(lo, lerp(hi, lo), hi)
            4 -> Triple(lerp(lo, hi), lo, hi)
            else -> Triple(hi, lo, lerp(hi, lo))
        }
        fun channel(value: Float) = (value * 255f).roundToInt().coerceIn(0, 255)
        return Color.rgb(channel(channels.first), channel(channels.second), channel(channels.third))
    }
    private fun growtopiaRuns(message: String): List<GrowRun> {
        val texts = mutableListOf(StringBuilder())
        val colours = mutableListOf<Int?>(null)
        var i = 0
        while (i < message.length) {
            val c = message[i]
            if (c != '`') {
                texts.last().append(c); i++; continue
            }
            if (i + 1 >= message.length) {
                texts.last().append(c); i++; continue
            }
            val code = message[i + 1]
            if (code == '`') {
                // A doubled backtick closes the current colour.
                if (colours.last() != null) {
                    if (texts.last().isEmpty()) colours[colours.lastIndex] = null
                    else { texts.add(StringBuilder()); colours.add(null) }
                }
                i += 2; continue
            }
            val rgb = growtopiaColors[code]
            if (rgb != null) {
                if (texts.last().isEmpty() && colours.last() == null) {
                    colours[colours.lastIndex] = rgb
                } else {
                    texts.add(StringBuilder()); colours.add(rgb)
                }
                i += 2; continue
            }
            // An unknown code keeps the backtick as text, exactly like the
            // client does, and the next character gets its own chance.
            texts.last().append(c); i++
        }
        return texts.indices.map { GrowRun(texts[it].toString(), colours[it]) }
    }
    private fun colorStripped(message: String): String =
        growtopiaRuns(message).joinToString("") { it.text }
    private fun formatConsoleLine(line: LogLine): CharSequence {
        val out = SpannableStringBuilder()
        if (line.botId != 0) {
            val start = out.length
            out.append("[#").append(line.botId.toString()).append(' ')
                .append(line.botName.ifEmpty { "bot" }).append("] ")
            out.setSpan(ForegroundColorSpan(botInk(line.botId)), start, out.length,
                Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        }
        if (line.subsystem.isNotEmpty()) {
            val start = out.length
            out.append(line.subsystem).append(' ')
            out.setSpan(ForegroundColorSpan(muted), start, out.length,
                Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        }
        val base = severityInk(line.level)
        // Game announcements pad their text with long space runs (and color
        // codes leave doubles behind); collapsed to single spaces the lines
        // stay scannable instead of sprawling across the row.
        var firstRun = true
        for (run in growtopiaRuns(line.message)) {
            var text = run.text.replace('\t', ' ').replace(Regex(" {2,}"), " ")
            if (firstRun || (out.isNotEmpty() && out[out.length - 1] == ' ')) text = text.trimStart()
            firstRun = false
            if (text.isEmpty()) continue
            val start = out.length
            out.append(text)
            out.setSpan(ForegroundColorSpan(run.rgb ?: base), start, out.length,
                Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        }
        return out
    }

    // -----------------------------------------------------------------------
    // Executor (Lua scripting, PC parity)
    // -----------------------------------------------------------------------
    private var executorQuery = ""
    private var executorEmptyView: TextView? = null

    private fun executorPage() {
        if (!BuildConfig.FULL_BOT_PROBE) { unavailablePage(pages[2]); return }
        if (!showVaultState()) return
        val data = fleet!!

        val live = data.bots.filter { BotSessions.status(it.id) == 1 || BotSessions.status(it.id) == 2 }
        if (executorBoundBot != null && live.none { it.id == executorBoundBot }) executorBoundBot = null
        val boundRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER_VERTICAL }
        val boundLabel = text("Bot: ", 13f, muted)
        val boundName = executorBoundBot?.let { id ->
            data.bots.firstOrNull { it.id == id }?.name?.ifEmpty { id } ?: id
        } ?: "Unbound (no bot)"
        val boundPicker = consoleChoice(boundName) { chooseExecutorBot(live) }
        executorBotButton = boundPicker
        boundRow.addView(boundLabel)
        boundRow.addView(boundPicker, LinearLayout.LayoutParams(0, -2, 1f))
        content.addView(boundRow, spaced(16))

        val toolbar = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        val newButton = consoleAction("New") { executorCreateForm() }.apply { maxLines = 1; textSize = 12f; setPadding(dp(4), dp(6), dp(4), dp(6)) }
        val saveButton = consoleAction("Save") { executorSave() }.apply { maxLines = 1; textSize = 12f; setPadding(dp(4), dp(6), dp(4), dp(6)) }
        val deleteButton = consoleAction("Delete") { executorDeleteConfirm() }.apply { maxLines = 1; textSize = 12f; setPadding(dp(4), dp(6), dp(4), dp(6)) }
        val runButton = consoleAction("Run", true) { executorRun() }.apply { maxLines = 1; textSize = 12f; setPadding(dp(4), dp(6), dp(4), dp(6)) }
        val stopButton = consoleAction("Stop") { executorStop() }.apply { maxLines = 1; textSize = 12f; setPadding(dp(4), dp(6), dp(4), dp(6)) }
        executorRunButton = runButton; executorStopButton = stopButton
        toolbar.addView(newButton, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(3) })
        toolbar.addView(saveButton, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(3); marginEnd = dp(3) })
        toolbar.addView(deleteButton, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(3); marginEnd = dp(3) })
        toolbar.addView(runButton, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(3); marginEnd = dp(3) })
        toolbar.addView(stopButton, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(3) })
        content.addView(toolbar, spaced(10))

        val search = EditText(this).apply {
            setSingleLine(true)
            hint = "Filter scripts"
            setTextColor(this@MainActivity.foreground); setHintTextColor(muted)
            textSize = 13f; minHeight = dp(40)
            setPadding(dp(12), 0, dp(12), 0)
            background = shape(surface, 10, border)
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            setText(executorQuery)
            addTextChangedListener(object : TextWatcher {
                override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
                override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
                override fun afterTextChanged(s: Editable?) {
                    val next = s?.toString().orEmpty()
                    if (next != executorQuery) {
                        executorQuery = next
                        applyExecutorFilter()
                    }
                }
            })
        }
        content.addView(search, spaced(10))

        val listHost = FrameLayout(this).apply {
            background = shape(surface, 12, border)
        }
        val list = ListView(this).apply {
            divider = null; dividerHeight = 0
            setPadding(dp(4), dp(4), dp(4), dp(4))
            setBackgroundColor(Color.TRANSPARENT)
            isNestedScrollingEnabled = true
        }
        executorList = list
        val adapter = object : ArrayAdapter<String>(this, android.R.layout.simple_list_item_1, mutableListOf()) {
            override fun getView(position: Int, convertView: View?, parent: ViewGroup): View {
                val view = super.getView(position, convertView, parent) as TextView
                val name = getItem(position) ?: ""
                val active = name == executorSelected
                view.text = name
                view.textSize = 13f
                view.setTextColor(if (active) accent else foreground)
                view.setTypeface(Typeface.MONOSPACE, if (active) Typeface.BOLD else Typeface.NORMAL)
                view.setPadding(dp(10), dp(8), dp(10), dp(8))
                view.minHeight = dp(36)
                view.setBackgroundColor(if (active) color(if (light) "#E8EEF8" else "#23262E") else Color.TRANSPARENT)
                return view
            }
        }
        executorAdapter = adapter
        list.adapter = adapter
        list.setOnItemClickListener { _, _, position, _ ->
            val name = adapter.getItem(position) ?: return@setOnItemClickListener
            executorSelectFile(name)
        }
        listHost.addView(list, FrameLayout.LayoutParams(-1, dp(136)))
        val listEmpty = text("No scripts yet. Tap New to create one.", 13f, muted).apply {
            gravity = Gravity.CENTER
            setPadding(dp(12), dp(16), dp(12), dp(16))
        }
        executorEmptyView = listEmpty
        listHost.addView(listEmpty, FrameLayout.LayoutParams(-1, dp(136)))
        content.addView(listHost, spaced(8))

        executorFiles = emptyList()
        executorRefreshFiles { files, selectedName ->
            val target = selectedName ?: files.firstOrNull().orEmpty()
            executorSelected = target
            applyExecutorFilter()
            executorLoadEditor(target)
        }

        val editor = EditText(this).apply {
            hint = "-- script.lua\nlog(\"hello\")"
            setTextColor(this@MainActivity.foreground); setHintTextColor(muted)
            textSize = 13f
            typeface = Typeface.MONOSPACE
            gravity = Gravity.TOP or Gravity.START
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_FLAG_MULTI_LINE or InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            minLines = 10
            setPadding(dp(10), dp(10), dp(10), dp(10))
            background = shape(surface, 12, border)
            setText("")
        }
        executorEditor = editor
        content.addView(editor, spaced(10))

        val status = text("idle", 12f, muted)
        executorStatus = status
        content.addView(status, spaced(8))

        val info = text("Output and errors appear in Console. Bound scripts tick on the bot session worker.", 12f, muted)
        content.addView(info, spaced(4))
    }
    private fun applyExecutorFilter() {
        val adapter = executorAdapter ?: return
        val q = executorQuery.trim()
        val shown = if (q.isEmpty()) executorFiles else executorFiles.filter { it.contains(q, ignoreCase = true) }
        adapter.clear()
        adapter.addAll(shown)
        adapter.notifyDataSetChanged()
        executorEmptyView?.visibility = if (shown.isEmpty()) View.VISIBLE else View.GONE
        executorEmptyView?.text = if (executorFiles.isEmpty()) "No scripts yet. Tap New to create one." else "No matching scripts"
    }
    private fun chooseExecutorBot(live: List<BotRecord>) {
        val labels = mutableListOf("Unbound (no bot)")
        live.forEach { labels.add(it.name.ifEmpty { it.id }) }
        val checked = if (executorBoundBot == null) 0 else (live.indexOfFirst { it.id == executorBoundBot } + 1).coerceAtLeast(0)
        dialogBuilder("Bind script to bot")
            .setSingleChoiceItems(labels.toTypedArray(), checked) { dialog, which ->
                executorBoundBot = if (which == 0) null else live.getOrNull(which - 1)?.id
                dialog.dismiss()
                renderPage(false)
            }
            .setNegativeButton("Cancel", null).show()
    }
    private fun executorCreateForm() {
        val fields = vertical().apply { setPadding(dp(22), 0, dp(22), dp(10)) }
        val nameField = formField(fields, "Script name", "script.lua")
        dialogBuilder("New script")
            .setView(fields)
            .setPositiveButton("Create") { _, _ ->
                var name = nameField.text.toString().trim()
                if (name.isEmpty()) { message("Name required"); return@setPositiveButton }
                if (!name.endsWith(".lua", ignoreCase = true)) name += ".lua"
                val initial = "-- $name\nlog(\"hello from $name\")\n"
                executorBusy = true
                consoleExecutor.execute {
                    val ok = runCatching { NativeLogin.nativeScriptWrite(name, initial) }.getOrDefault(false)
                    runOnUiThread {
                        executorBusy = false
                        if (isDestroyed) return@runOnUiThread
                        if (ok) {
                            executorSelected = name
                            executorRefreshFiles { _, _ ->
                                applyExecutorFilter()
                                executorLoadEditor(name)
                            }
                        } else message("Could not create the script")
                    }
                }
            }
            .setNegativeButton("Cancel", null).show()
    }
    private fun executorDeleteConfirm() {
        val name = executorSelected
        if (name.isEmpty()) { message("Select a script first"); return }
        dialogBuilder("Delete script")
            .setMessage("Delete $name?")
            .setPositiveButton("Delete") { _, _ ->
                executorBusy = true
                consoleExecutor.execute {
                    val ok = runCatching { NativeLogin.nativeScriptDelete(name) }.getOrDefault(false)
                    runOnUiThread {
                        executorBusy = false
                        if (isDestroyed) return@runOnUiThread
                        if (ok) {
                            if (executorSelected == name) executorSelected = ""
                            executorRefreshFiles { files, _ ->
                                executorSelected = files.firstOrNull().orEmpty()
                                applyExecutorFilter()
                                executorLoadEditor(executorSelected)
                            }
                        } else message("Delete failed")
                    }
                }
            }
            .setNegativeButton("Cancel", null).show()
    }
    private fun executorSave() {
        if (executorSelected.isEmpty()) { message("Select a script first"); return }
        val source = executorEditor?.text?.toString().orEmpty()
        val name = executorSelected
        executorBusy = true
        consoleExecutor.execute {
            val ok = runCatching { NativeLogin.nativeScriptWrite(name, source) }.getOrDefault(false)
            runOnUiThread {
                executorBusy = false
                if (isDestroyed) return@runOnUiThread
                message(if (ok) "Saved $name" else "Save failed")
                if (ok) executorRefreshFiles()
            }
        }
    }
    // The system-browser Google flow ends here: Growtopia redirects to
    // grow://?token=..., singleTask delivers it into this Activity and the
    // pending dialog completes the bot with the captured ltoken.
    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        if (intent == null) return
        setIntent(intent)
        consumeSignInRedirect(intent.data)
    }
    private fun consumeSignInRedirect(data: Uri?) {
        val pending = pendingGoogleSignIn ?: return
        if (data == null || !data.scheme.equals("grow", ignoreCase = true)) return
        val info = data.getQueryParameter("info")
        val token = data.getQueryParameter("token")
        if (token.isNullOrEmpty() && info.isNullOrEmpty()) {
            pendingGoogleSignIn = null
            message("Growtopia sign-in redirect carried no token")
            return
        }
        // Sentinel's capture shape: the redirect carries info+token and a
        // validate path; the native exchange follows the reconstructed
        // https validate URL and tries info/token as refresh candidates.
        val blob = "https://login.growtopiagame.com" + (data.path ?: "") + "\n" + (info ?: "") + "\n" + (token ?: "")
        completeGoogleRedirectToken(blob)
    }

    // Shared by the grow:// intent and the manual paste-link fallback for
    // browsers that never fire the intent (the pending dialog completes
    // with the exchanged ltoken either way). Accepts either the blob above
    // ("validateUrl \n info \n token"), a validate URL alone, or a bare
    // refresh token from the legacy simulated-redirect tests.
    private fun completeGoogleRedirectToken(redirectData: String) {
        val pending = pendingGoogleSignIn ?: return
        pendingGoogleSignIn = null
        // Growtopia redirects with ?token=<web session>; the game ltoken needs
        // the checktoken exchange (sentinel does the same in libsentinel.so).
        vaultExecutor.execute {
            val reply = runCatching {
                NativeLogin.nativeExchangeGoogleRedirect(redirectData, pending.rid, pending.mac, pending.wk)
            }.getOrNull()
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                if (reply != null && reply.startsWith("OK\t")) {
                    pending.onToken(reply.removePrefix("OK\t"))
                } else {
                    message(reply?.removePrefix("ERR\t") ?: "Google sign-in failed; try again")
                }
            }
        }
    }
    private fun executorRun() {
        val name = executorSelected.ifEmpty { "scratch.lua" }
        val boundId = executorBoundBot
        val handle = if (boundId == null) 0L else {
            val found = BotSessions.handleFor(boundId)
            if (found == null) { message("Selected bot is not running"); return }
            found
        }
        val source = executorEditor?.text?.toString().orEmpty()
        if (source.isBlank()) { message("Script is empty"); return }
        executorBusy = true
        consoleExecutor.execute {
            val result = runCatching { NativeLogin.nativeScriptRun(handle, name, source) }.getOrDefault(-1)
            runOnUiThread {
                executorBusy = false
                if (isDestroyed) return@runOnUiThread
                if (result != 0) message("Run refused (code $result)")
                else message("Started $name")
                refreshExecutorStatus()
            }
        }
    }
    private fun executorStop() {
        consoleExecutor.execute {
            runCatching { NativeLogin.nativeScriptStop() }
            runOnUiThread { if (!isDestroyed) refreshExecutorStatus() }
        }
    }
    private fun executorSelectFile(name: String) {
        executorSelected = name
        executorAdapter?.notifyDataSetChanged()
        executorLoadEditor(name)
    }
    private fun executorRefreshFiles(onDone: ((List<String>, String?) -> Unit)? = null) {
        consoleExecutor.execute {
            val rows = runCatching { NativeLogin.nativeScriptList() }.getOrNull() ?: emptyArray()
            val files = rows.mapNotNull { it.split('\t').firstOrNull()?.takeIf { name -> name.isNotEmpty() } }
            runOnUiThread {
                if (isDestroyed) return@runOnUiThread
                executorFiles = files
                val keep = files.firstOrNull { it == executorSelected }
                if (onDone != null) onDone(files, keep)
                else {
                    if (keep == null && executorSelected.isNotEmpty()) {
                        executorSelected = files.firstOrNull().orEmpty()
                        executorLoadEditor(executorSelected)
                    }
                    applyExecutorFilter()
                }
            }
        }
    }
    private fun executorLoadEditor(name: String) {
        if (name.isEmpty()) { executorEditor?.setText(""); return }
        consoleExecutor.execute {
            val source = runCatching { NativeLogin.nativeScriptRead(name) }.getOrNull()
            runOnUiThread {
                if (isDestroyed || executorSelected != name) return@runOnUiThread
                executorEditor?.setText(source ?: "")
            }
        }
    }
    private fun refreshExecutorStatus() {
        if (executorStatus == null || executorRunButton == null || executorStopButton == null) return
        consoleExecutor.execute {
            val json = runCatching { NativeLogin.nativeScriptStatus() }.getOrNull()
            runOnUiThread {
                if (isDestroyed || executorStatus == null) return@runOnUiThread
                val state = Regex("\"state\":(-?\\d+)").find(json ?: "")?.groupValues?.get(1)?.toIntOrNull() ?: -1
                val error = Regex("\"error\":\"([^\"]*)\"").find(json ?: "")?.groupValues?.get(1) ?: ""
                val stats = Regex("\"stats\":\"([^\"]*)\"").find(json ?: "")?.groupValues?.get(1) ?: ""
                val activeName = Regex("\"name\":\"([^\"]*)\"").find(json ?: "")?.groupValues?.get(1) ?: ""
                val running = json?.contains("\"running\":true") == true
                val label = when (state) {
                    0 -> "loaded"
                    1 -> "running"
                    2 -> "stopped"
                    3 -> "error"
                    else -> "idle"
                }
                val nextStatus = buildString {
                    if (activeName.isNotEmpty()) append(activeName).append(" · ")
                    append(label)
                    if (error.isNotEmpty()) append(" · ").append(error.replace("\\\"", "\"").replace("\\n", " "))
                    if (stats.isNotEmpty()) append(" · ").append(stats)
                }
                if (executorStatus?.text?.toString() != nextStatus) {
                    executorStatus?.text = nextStatus
                }
                executorStatus?.setTextColor(when (state) {
                    1 -> accent
                    3 -> errorInk
                    else -> muted
                })
                executorRunButton?.alpha = if (running) .5f else 1f
                executorStopButton?.alpha = if (running) 1f else .5f
            }
        }
    }

    private inner class ConsoleAdapter : BaseAdapter() {
        override fun getCount(): Int = consoleFiltered.size
        override fun getItem(position: Int): Any = consoleFiltered[position]
        override fun getItemId(position: Int): Long = consoleFiltered[position].seq
        override fun getView(position: Int, convertView: View?, parent: ViewGroup): View {
            val row = (convertView as? TextView) ?: TextView(this@MainActivity).apply {
                typeface = Typeface.MONOSPACE
                textSize = 12.5f
                setTextIsSelectable(false)
                setLineSpacing(dp(2).toFloat(), 1.12f)
                setPadding(dp(12), dp(7), dp(12), dp(7))
            }
            val line = consoleFiltered[position]
            // Severity tint instead of a boxed row: errors and warnings catch
            // the eye while scanning, info rows stay quiet.
            row.background = when {
                line.level >= 4 -> shape(Color.argb(26, 242, 109, 109), 0)
                line.level == 3 -> shape(Color.argb(20, 242, 184, 75), 0)
                else -> null
            }
            row.text = formatConsoleLine(line)
            return row
        }
    }

    private fun licenseForm() {
        val fields = vertical().apply { setPadding(dp(20), 0, dp(20), dp(8)) }
        val code = formField(fields, "License code", secret = true)
        // No server field: activation always uses DEFAULT_LICENSE_SERVER
        // (the same default the desktop client uses).
        val footerText = "Have a problem? or buy a license? Join Discord"
        val footerStart = footerText.indexOf("Discord")
        val footer = SpannableString(footerText)
        footer.setSpan(ForegroundColorSpan(color("#5865F2")), footerStart,
            footerStart + "Discord".length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        footer.setSpan(object : ClickableSpan() {
            override fun onClick(view: View) {
                runCatching {
                    startActivity(Intent(Intent.ACTION_VIEW, Uri.parse("https://discord.gg/GUZtptNGkw")))
                }
            }
            override fun updateDrawState(ds: TextPaint) {
                ds.color = color("#5865F2")
                ds.isUnderlineText = false
            }
        }, footerStart, footerStart + "Discord".length, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE)
        fields.addView(TextView(this).apply {
            text = footer; textSize = 12f; setTextColor(muted); gravity = Gravity.CENTER
            movementMethod = LinkMovementMethod.getInstance()
            highlightColor = Color.TRANSPARENT
            setPadding(0, dp(14), 0, dp(6))
        })
        val scroll = ScrollView(this).apply { addView(fields) }
        val dialog = dialogBuilder("Activate license").setView(scroll)
            .setNegativeButton("Cancel", null).setPositiveButton("Activate", null).create()
        dialog.setOnShowListener {
            dialog.getButton(DialogInterface.BUTTON_POSITIVE).setOnClickListener {
                val enteredCode = code.text.toString().trim()
                if (enteredCode.isEmpty()) { message("Enter your license code"); return@setOnClickListener }
                dialog.dismiss(); saving = true; renderPage(false)
                vaultExecutor.execute {
                    val result = runCatching { LicenseRuntime.activate(applicationContext, vault, enteredCode, DEFAULT_LICENSE_SERVER) }
                    val updated = runCatching { vault.load() }.getOrNull()
                    runOnUiThread {
                        if (!isDestroyed) {
                            saving = false; if (updated != null) fleet = updated
                            if (result.getOrNull() is LicenseResult.Available) message("License activated") else message("License activation failed; check server and code")
                            if (selected == 7) renderPage(false)
                        }
                    }
                }
            }
        }
        dialog.show()
    }
    @Suppress("DEPRECATION")
    override fun onBackPressed() {
        if (openPopups.isNotEmpty()) {
            val top = openPopups.last()
            if (top.cancelable) top.dismiss()
        }
        else if (detailBotId != null) { detailBotId = null; renderPage(false) }
        else if (selected != 0) { selected = 0; forcePortraitAfterLeavingWorld(); renderNavigation(); renderPage(true) }
        else super.onBackPressed()
    }
    private fun vertical() = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    private fun text(value: String, size: Float, ink: Int, bold: Boolean = false) = TextView(this).apply {
        text = value; textSize = size; setTextColor(ink); if (bold) setTypeface(typeface, Typeface.BOLD)
    }
    // Drawn vector icon as a TextView's start compound drawable (replaces
    // text-glyph iconography). Null res clears any compound icon.
    private fun setStartIcon(view: TextView, resId: Int?, sizeDp: Int = 14, tintColor: Int = view.currentTextColor) {
        if (resId == null) {
            view.setCompoundDrawables(null, null, null, null)
            return
        }
        @Suppress("DEPRECATION")
        val drawable = resources.getDrawable(resId, theme)?.mutate() ?: return
        drawable.setTint(tintColor)
        drawable.setBounds(0, 0, dp(sizeDp), dp(sizeDp))
        view.setCompoundDrawables(drawable, null, null, null)
        view.compoundDrawablePadding = dp(6)
    }
    // Same, as an end compound drawable.
    private fun setEndIcon(view: TextView, resId: Int?, sizeDp: Int = 14, tintColor: Int = view.currentTextColor) {
        if (resId == null) {
            view.setCompoundDrawables(null, null, null, null)
            return
        }
        @Suppress("DEPRECATION")
        val drawable = resources.getDrawable(resId, theme)?.mutate() ?: return
        drawable.setTint(tintColor)
        drawable.setBounds(0, 0, dp(sizeDp), dp(sizeDp))
        view.setCompoundDrawables(null, null, drawable, null)
        view.compoundDrawablePadding = dp(6)
    }
    private fun shape(fill: Int, radius: Int, stroke: Int = Color.TRANSPARENT) = GradientDrawable().apply {
        setColor(fill); cornerRadius = dp(radius).toFloat(); if (stroke != Color.TRANSPARENT) setStroke(dp(1), stroke)
    }
    private fun spaced(top: Int) = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply { topMargin = dp(top) }
    private fun color(value: String) = Color.parseColor(value)
    private fun dp(value: Int) = (value * resources.displayMetrics.density + .5f).toInt()
}


