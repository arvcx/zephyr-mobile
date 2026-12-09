package com.zephyr.mobile

import android.animation.ValueAnimator
import android.app.Activity
import android.app.AlertDialog
import android.content.DialogInterface
import android.text.InputType
import android.view.WindowManager
import android.widget.ArrayAdapter
import android.widget.CheckBox
import android.widget.EditText
import android.widget.Spinner
import android.widget.Switch
import java.util.concurrent.Executors
import android.graphics.BitmapFactory
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.accessibility.AccessibilityEvent
import android.widget.HorizontalScrollView
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast

class MainActivity : Activity() {
    companion object {
        init { System.loadLibrary("zephyr_mobile") }
        private val vaultExecutor = LicenseRuntime.executor
        private val proxyExecutor = Executors.newSingleThreadExecutor()
    }
    private external fun protocolReady(): Boolean

    private data class Page(val title: String, val subtitle: String, val emptyTitle: String, val detail: String)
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
    private var selected = 0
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
    private lateinit var navigation: LinearLayout
    private lateinit var navScroll: HorizontalScrollView
    private val protocolOk by lazy { protocolReady() }
    private lateinit var vault: VaultStore
    private var fleet: VaultData? = null
    private var vaultError: String? = null
    private var saving = false
    private val statusHandler = Handler(Looper.getMainLooper())
    private val botStatusViews = mutableMapOf<String, TextView>()
    private var lastLicenseState: LicenseResult? = null
    private val statusTick = object : Runnable {
        override fun run() {
            if (selected == 0 || selected == 1) botStatusViews.forEach { (id, view) -> view.text = botStatusText(id) }
            val current = LicenseRuntime.state
            if (BuildConfig.LOGIN_PROBE && current != lastLicenseState) {
                lastLicenseState = current
                if (!saving && (selected == 0 || selected == 1 || selected == 6 || selected == 7)) renderPage(false)
            }
            statusHandler.postDelayed(this, 1000)
        }
    }

    override fun onCreate(state: Bundle?) {
        super.onCreate(state)
        selected = state?.getInt("page", 0)?.coerceIn(0, pages.lastIndex) ?: 0
        themeName = getPreferences(MODE_PRIVATE).getString("theme", "Dark") ?: "Dark"
        if (!themes.containsKey(themeName)) themeName = "Dark"
        render()
        vaultExecutor.execute {
            val result = runCatching { vault = VaultStore(applicationContext); vault.load() }
            if (result.isSuccess && BuildConfig.LOGIN_PROBE) LicenseRuntime.restore(applicationContext, vault)
            runOnUiThread {
                if (!isDestroyed) {
                    result.onSuccess { fleet = it }.onFailure { vaultError = "Saved fleet data could not be opened. No data was changed." }
                    if (selected == 0 || selected == 1 || selected == 5) renderPage(false)
                }
            }
        }
    }
    override fun onStart() { super.onStart(); statusHandler.post(statusTick) }
    override fun onStop() { statusHandler.removeCallbacks(statusTick); super.onStop() }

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
        val header = LinearLayout(this).apply {
            gravity = Gravity.CENTER_VERTICAL; setPadding(dp(20), dp(14), dp(20), dp(12))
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
        titles.addView(text("ANDROID PREVIEW", 10f, muted, true).apply { letterSpacing = .1f })
        header.addView(titles, LinearLayout.LayoutParams(0, -2, 1f))
        header.addView(text("PREVIEW", 10f, accent, true).apply {
            setPadding(dp(10), dp(6), dp(10), dp(6)); background = shape(surface, 20, border)
        })
        root.addView(header)
        navScroll = HorizontalScrollView(this).apply { isHorizontalScrollBarEnabled = false; isFillViewport = false }
        navigation = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; setPadding(dp(14), 0, dp(14), dp(8)) }
        navScroll.addView(navigation); root.addView(navScroll)
        val divider = View(this).apply { setBackgroundColor(border) }
        root.addView(divider, LinearLayout.LayoutParams(-1, dp(1)))
        val scroll = ScrollView(this).apply { isFillViewport = true; isVerticalScrollBarEnabled = false }
        content = vertical().apply { setPadding(dp(20), dp(26), dp(20), dp(30)) }
        scroll.addView(content); root.addView(scroll, LinearLayout.LayoutParams(-1, 0, 1f))
        renderNavigation(); renderPage(false)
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
                    if (selected != index) { selected = index; renderNavigation(); renderPage(true) }
                }
            }
            navigation.addView(item)
            if (active) item.post { navScroll.smoothScrollTo((item.left - dp(32)).coerceAtLeast(0), 0) }
        }
    }
    private fun renderPage(animate: Boolean) {
        content.removeAllViews()
        botStatusViews.clear()
        val page = pages[selected]
        content.addView(text(page.title, 29f, foreground, true))
        content.addView(text(page.subtitle, 14f, muted).apply { setPadding(0, dp(6), 0, 0) })
        when (selected) {
            0, 1 -> botsPage()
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
    }
    private fun unavailablePage(page: Page) {
        val banner = vertical().apply { setPadding(dp(20), dp(20), dp(20), dp(20)); background = shape(surface, 18, border) }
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
        setPadding(dp(18), dp(18), dp(18), dp(18)); background = shape(surface, 18, border)
    }
    private fun action(label: String, primary: Boolean = false, onClick: () -> Unit): TextView =
        text(label, 14f, if (primary) (if (light) Color.WHITE else background) else foreground, true).apply {
            gravity = Gravity.CENTER; minHeight = dp(48); setPadding(dp(16), dp(6), dp(16), dp(6))
            background = shape(if (primary) accent else surface, 12, if (primary) Color.TRANSPARENT else border)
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
            content.addView(text("Opening encrypted fleet…", 14f, muted), spaced(24)); return false
        }
        return true
    }
    private fun botsPage() {
        if (!showVaultState()) return
        val data = fleet!!
        val note = text(if (BuildConfig.LOGIN_PROBE) "Login is experimental; automation is still being ported." else "Accounts are stored on this device. Login and automation are not connected yet.", 14f, muted)
        note.setLineSpacing(dp(3).toFloat(), 1f); content.addView(note, spaced(18))
        content.addView(action("+  Add bot", true) { botForm(null) }, spaced(20))
        if (data.bots.isEmpty()) {
            val empty = card(); empty.addView(text("No bots yet", 18f, foreground, true))
            empty.addView(text("Add an account to prepare your fleet.", 14f, muted).apply { setPadding(0, dp(8), 0, 0) })
            content.addView(empty, spaced(12))
        }
        data.bots.forEach { bot ->
            val panel = card()
            panel.addView(text(bot.name, 18f, foreground, true))
            val proxy = data.proxies.firstOrNull { it.id == bot.proxyId }?.name ?: "Direct"
            panel.addView(text((if (bot.loginType == "growid") "GrowID" else "ltoken") + "  ·  " + proxy, 13f, muted).apply { setPadding(0, dp(6), 0, 0) })
            val status = text(if (BuildConfig.LOGIN_PROBE) botStatusText(bot.id) else "Saved locally; bot engine unavailable", 13f, accent).apply { setPadding(0, dp(12), 0, 0) }
            panel.addView(status)
            if (BuildConfig.LOGIN_PROBE) {
                botStatusViews[bot.id] = status
                panel.addView(action(if (BotSessions.hasSession(bot.id)) "Stop / clear" else "Connect", true) {
                    if (BotSessions.hasSession(bot.id)) stopBot(bot.id) else startBot(bot.id)
                }, spaced(12))
                if (BuildConfig.FULL_BOT_PROBE && BotSessions.hasSession(bot.id)) {
                    panel.addView(action("Enter world") { worldForm(bot.id) }, spaced(8))
                    val farmActions = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
                    farmActions.addView(action("Start Farm") { farmForm(bot.id) }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(6) })
                    farmActions.addView(action("Stop Farm") {
                        if (!BotSessions.requestFarm(bot.id, false)) message("Bot is not connected or a request is pending")
                        else message("Stop requested")
                    }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(6) })
                    panel.addView(farmActions, spaced(8))
                }
            }
            if (BuildConfig.FULL_BOT_PROBE) {
                val collect = Switch(this).apply {
                    text = "Auto Collect"; setTextColor(this@MainActivity.foreground); textSize = 14f
                    minHeight = dp(48); isChecked = bot.autoCollect; isEnabled = !saving
                    setOnCheckedChangeListener { _, enabled -> setAutoCollect(bot.id, enabled) }
                }
                panel.addView(collect, spaced(8))
                panel.addView(text("Collects in world when enabled; requires automation access.", 12f, muted))
                panel.addView(action("Collect options") { collectOptionsForm(bot) }, spaced(8))
            }
            val buttons = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; setPadding(0, dp(12), 0, 0) }
            buttons.addView(action("Edit") { if (BotSessions.hasSession(bot.id)) message("Stop the bot before editing") else botForm(bot) }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginEnd = dp(6) })
            buttons.addView(action("Remove") { if (BotSessions.hasSession(bot.id)) message("Stop the bot before removing") else confirmRemoveBot(bot) }, LinearLayout.LayoutParams(0, -2, 1f).apply { marginStart = dp(6) })
            panel.addView(buttons); content.addView(panel, spaced(12))
        }
    }
    private fun botStatusText(id: String): String = when (BotSessions.status(id)) {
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
                if (BotSessions.requestFarm(botId, true, id)) { dialog.dismiss(); message("Farm request queued") }
                else message("Bot must be in a world with no farm request pending")
            }
        }
        dialog.show()
    }
    private fun collectOptionsForm(bot: BotRecord) {
        val fields = vertical().apply { setPadding(dp(22), 0, dp(22), dp(10)) }
        val range = formField(fields, "Pickup reach (tiles)", bot.collectRange.toString(), numeric = true)
        val gems = CheckBox(this).apply { text = "Ignore gems"; setTextColor(this@MainActivity.foreground); isChecked = bot.ignoreGems }
        val essences = CheckBox(this).apply { text = "Ignore essences"; setTextColor(this@MainActivity.foreground); isChecked = bot.ignoreEssences }
        fields.addView(gems); fields.addView(essences)
        val blacklist = formField(fields, "Ignored item IDs", bot.collectBlacklist.joinToString(", "), hint = "Example: 14, 15, 112")
        val scroll = ScrollView(this).apply { isFillViewport = false; addView(fields) }
        val dialog = dialogBuilder("Collect options").setView(scroll).setNegativeButton("Cancel", null)
            .setPositiveButton("Save", null).create()
        dialog.setOnShowListener {
            dialog.getButton(DialogInterface.BUTTON_POSITIVE).setOnClickListener {
                val tiles = range.text.toString().toIntOrNull()
                if (tiles == null || tiles !in 1..25) { message("Pickup reach must be 1–25 tiles"); return@setOnClickListener }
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
    private fun message(text: String) { Toast.makeText(this, text, Toast.LENGTH_LONG).show() }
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
        content.addView(action("+  Add proxy", true) { proxyForm(null) }, spaced(20))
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
    private fun formSpinner(container: LinearLayout, label: String, options: List<String>, initial: Int): Spinner {
        container.addView(text(label, 13f, foreground, true).apply { setPadding(0, dp(14), 0, dp(4)) })
        return Spinner(this).apply {
            adapter = object : ArrayAdapter<String>(this@MainActivity, android.R.layout.simple_spinner_item, options) {
                override fun getView(position: Int, convertView: View?, parent: ViewGroup): View =
                    super.getView(position, convertView, parent).apply {
                        (this as? TextView)?.setTextColor(this@MainActivity.foreground)
                    }
                override fun getDropDownView(position: Int, convertView: View?, parent: ViewGroup): View =
                    super.getDropDownView(position, convertView, parent).apply {
                        (this as? TextView)?.setTextColor(this@MainActivity.foreground)
                        setBackgroundColor(surface)
                    }
            }.also { it.setDropDownViewResource(android.R.layout.simple_spinner_dropdown_item) }
            setSelection(initial.coerceIn(0, options.lastIndex)); minimumHeight = dp(48)
            contentDescription = label
            container.addView(this, LinearLayout.LayoutParams(-1, -2))
        }
    }
    private fun dialogBuilder(title: String): AlertDialog.Builder = AlertDialog.Builder(this,
        if (light) android.R.style.Theme_Material_Light_Dialog_Alert else android.R.style.Theme_Material_Dialog_Alert).setTitle(title)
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
        form(if (old == null) "Add bot" else "Edit bot") { fields ->
            val name = formField(fields, "Bot name", old?.name ?: "")
            val login = formSpinner(fields, "Login method", listOf("GrowID + password", "ltoken"), if (old?.loginType == "ltoken") 1 else 0)
            val loginId = formField(fields, "GrowID", old?.loginId ?: "", hint = "Required for GrowID login")
            val secret = formField(fields, "Password or ltoken", secret = true, hint = if (old == null) "Required" else "Leave blank to keep existing")
            val choices = listOf("Direct connection") + data.proxies.map { it.name }
            val proxy = formSpinner(fields, "Connection", choices, if (old?.proxyId == null) 0 else 1 + data.proxies.indexOfFirst { it.id == old.proxyId }.coerceAtLeast(0))
            val buildData: () -> VaultData? = {
                val kind = if (login.selectedItemPosition == 0) "growid" else "ltoken"
                val input = secret.text.toString()
                val credential = if (input.isEmpty() && old?.loginType == kind) old.secret else input
                val record = BotRecord(old?.id ?: VaultStore.id(), name.text.toString().trim(), kind,
                    if (kind == "growid") loginId.text.toString().trim() else "", credential,
                    if (proxy.selectedItemPosition == 0) null else data.proxies[proxy.selectedItemPosition - 1].id,
                    old?.rid ?: "", old?.mac ?: "", old?.wk ?: "", old?.autoCollect ?: false,
                    old?.collectRange ?: 5, old?.ignoreGems ?: false, old?.ignoreEssences ?: false,
                    old?.collectBlacklist ?: emptyList())
                data.copy(bots = data.bots.filterNot { it.id == old?.id } + record)
            }
            buildData
        }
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
                is LicenseResult.Available -> if (state.offlineGrace) "Active; offline grace" else "Active"
                is LicenseResult.Failed -> "Activation unavailable; code ${state.code}"
                LicenseResult.NeedsActivation -> "Activation required"
            }
            license.addView(text(status, 14f, muted).apply { setPadding(0, dp(8), 0, 0) })
            license.addView(action("Activate license") { licenseForm() }, spaced(12))
            content.addView(license, spaced(24))
        }
        val card = vertical().apply { setPadding(dp(18), dp(18), dp(18), dp(18)); background = shape(surface, 18, border) }
        card.addView(text("Appearance", 18f, foreground, true))
        card.addView(text("Choose a Zephyr theme", 13f, muted).apply { setPadding(0, dp(6), 0, dp(14)) })
        themes.entries.chunked(3).forEach { row ->
            val line = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
            row.forEach { (name, tone) ->
                val choice = text(name + if (themeName == name) " ✓" else "", 13f, if (themeName == name) foreground else muted, themeName == name).apply {
                    gravity = Gravity.CENTER; minHeight = dp(48); background = shape(this@MainActivity.background, 10, if (themeName == name) tone else border)
                    contentDescription = "$name theme" + if (themeName == name) ", selected" else ""
                    setOnClickListener { themeName = name; getPreferences(MODE_PRIVATE).edit().putString("theme", name).apply(); render() }
                }
                val params = LinearLayout.LayoutParams(0, -2, 1f).apply { setMargins(dp(3), dp(3), dp(3), dp(3)) }
                line.addView(choice, params)
            }
            card.addView(line)
        }
        content.addView(card, spaced(top = 24))
        val info = vertical().apply { setPadding(dp(18), dp(18), dp(18), dp(18)); background = shape(surface, 18, border) }
        info.addView(text("About this build", 18f, foreground, true))
        info.addView(text("Android preview · Native engine port in progress", 13f, muted).apply { setPadding(0, dp(8), 0, 0) })
        content.addView(info, spaced(top = 12))
    }
    private fun licenseForm() {
        val fields = vertical().apply { setPadding(dp(20), 0, dp(20), dp(8)) }
        val code = formField(fields, "License code", secret = true)
        val server = formField(fields, "HTTPS license server", hint = "https://example.com")
        val scroll = ScrollView(this).apply { addView(fields) }
        val dialog = dialogBuilder("Activate license").setView(scroll)
            .setNegativeButton("Cancel", null).setPositiveButton("Activate", null).create()
        dialog.setOnShowListener {
            dialog.getButton(DialogInterface.BUTTON_POSITIVE).setOnClickListener {
                val enteredCode = code.text.toString().trim()
                val enteredServer = server.text.toString().trim()
                if (enteredCode.isEmpty() || enteredServer.isEmpty()) { message("Enter your license code and HTTPS server"); return@setOnClickListener }
                dialog.dismiss(); saving = true; renderPage(false)
                vaultExecutor.execute {
                    val result = runCatching { LicenseRuntime.activate(applicationContext, vault, enteredCode, enteredServer) }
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
    override fun onBackPressed() { if (selected != 0) { selected = 0; renderNavigation(); renderPage(true) } else super.onBackPressed() }
    private fun vertical() = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
    private fun text(value: String, size: Float, ink: Int, bold: Boolean = false) = TextView(this).apply {
        text = value; textSize = size; setTextColor(ink); if (bold) setTypeface(typeface, Typeface.BOLD)
    }
    private fun shape(fill: Int, radius: Int, stroke: Int = Color.TRANSPARENT) = GradientDrawable().apply {
        setColor(fill); cornerRadius = dp(radius).toFloat(); if (stroke != Color.TRANSPARENT) setStroke(dp(1), stroke)
    }
    private fun spaced(top: Int) = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply { topMargin = dp(top) }
    private fun color(value: String) = Color.parseColor(value)
    private fun dp(value: Int) = (value * resources.displayMetrics.density + .5f).toInt()
}


