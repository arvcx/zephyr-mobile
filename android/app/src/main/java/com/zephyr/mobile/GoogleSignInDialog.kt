package com.zephyr.mobile

import android.annotation.SuppressLint
import android.app.Activity
import android.app.AlertDialog
import android.graphics.Color
import android.os.Handler
import android.os.Looper
import android.view.Gravity
import android.view.ViewGroup
import android.view.WindowManager
import android.webkit.CookieManager
import android.webkit.WebChromeClient
import android.webkit.WebResourceRequest
import android.webkit.WebSettings
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.TextView
import org.json.JSONObject

/**
 * In-app WebView Google sign-in mirroring desktop GoogleSignIn + SignInScripts.hpp:
 * loads the live dashboard Google URL, optionally pre-types email, leaves an
 * account chooser via "Use another account", auto-fills Growtopia's new-account
 * logon-name form if needed, and captures the resulting ltoken from the JSON
 * response body or Growtopia cookie store.
 */
internal object GoogleSignInDialog {

    private const val PAGE_TEXT_PROBE = """(function(){
var parts=[];
function push(d){try{if(!d||!d.body){return;}
var t=d.body.innerText||d.body.textContent;
if(t){parts.push(t);}}catch(e){}}
push(document);
var f=document.querySelectorAll('iframe');
for(var i=0;i<f.length;i++){try{push(f[i].contentDocument);}catch(e){}}
return parts.join('\n');})()"""

    private const val CHOOSE_ACCOUNT_SCRIPT = """(function(){
var rows=document.querySelectorAll('[data-identifier]');
if(!rows||rows.length===0){return 'identifier';}
var links=document.querySelectorAll('div[role="link"]');
var addNew=null;
for(var j=0;j<links.length;j++){
if(!links[j].hasAttribute('data-identifier')){addNew=links[j];}}
if(addNew){addNew.click();return 'another';}
return 'stuck';})()"""

    private const val EMAIL_TYPE_TAIL = """(function(){
var input=document.querySelector('input[type=email]')
||document.querySelector('input[name=identifier]')
||document.querySelector('input[type=text]');
if(!input){return 'noinput';}
if(input.value){return 'filled';}
var text=SYLPHE_EMAIL;
if(!text){return 'noinput';}
input.focus();
var i=0;
function tick(){
if(i>=text.length){return;}
var ch=text.charAt(i++);
var done=false;
try{done=document.execCommand('insertText',false,ch);}catch(e){done=false;}
if(!done){input.value+=ch;
try{input.dispatchEvent(new Event('input',{bubbles:true}));}catch(e){}}
try{input.setSelectionRange(input.value.length,input.value.length);}catch(e){}
var delay=35+Math.floor(Math.random()*95);
if(ch==='@'||ch==='.'){delay+=120+Math.floor(Math.random()*180);}
setTimeout(tick,delay);
}
setTimeout(tick,250+Math.floor(Math.random()*350));
return 'typing';})()"""

    @SuppressLint("SetJavaScriptEnabled")
    fun show(
        activity: Activity,
        startUrl: String,
        email: String,
        suggestedAccountName: String,
        dark: Boolean,
        onSuccess: (ltoken: String, accountName: String) -> Unit,
        onCancelOrFail: (reason: String?) -> Unit
    ) {
        val density = activity.resources.displayMetrics.density
        fun dp(v: Int) = (v * density + 0.5f).toInt()

        val root = LinearLayout(activity).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(if (dark) Color.parseColor("#101114") else Color.parseColor("#F4F5F7"))
        }

        val statusBar = TextView(activity).apply {
            text = "Loading Google sign-in..."
            textSize = 12f
            setTextColor(if (dark) Color.parseColor("#A0A7B4") else Color.parseColor("#626A78"))
            setPadding(dp(12), dp(8), dp(12), dp(6))
            maxLines = 2
        }
        root.addView(statusBar)

        val progress = ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 100
            progress = 10
        }
        root.addView(progress, LinearLayout.LayoutParams(-1, dp(3)))

        val dm = activity.resources.displayMetrics
        val webHeight = (dm.heightPixels * 0.68f).toInt().coerceAtLeast(dp(360))
        val webView = WebView(activity)
        root.addView(webView, LinearLayout.LayoutParams(-1, webHeight))

        val themeId = if (dark) android.R.style.Theme_Material_Dialog else android.R.style.Theme_Material_Light_Dialog
        val dialog = AlertDialog.Builder(activity, themeId)
            .setTitle("Sign in with Google")
            .setView(root)
            .setNegativeButton("Cancel", null)
            .create()

        val handler = Handler(Looper.getMainLooper())
        var finished = false
        var emailTyped = false
        var nameSubmitted = false
        var resolvedAccountName = ""

        fun cleanupAndDismiss() {
            handler.removeCallbacksAndMessages(null)
            runCatching {
                webView.stopLoading()
                webView.loadUrl("about:blank")
                (webView.parent as? ViewGroup)?.removeView(webView)
                webView.destroy()
            }
            val cm = CookieManager.getInstance()
            cm.removeAllCookies(null)
            cm.flush()
            if (dialog.isShowing) dialog.dismiss()
        }

        fun succeed(token: String) {
            if (finished) return
            finished = true
            val accountName = resolvedAccountName.ifEmpty { suggestedAccountName }
            cleanupAndDismiss()
            onSuccess(token, accountName)
        }

        fun failOrCancel(reason: String?) {
            if (finished) return
            finished = true
            cleanupAndDismiss()
            onCancelOrFail(reason)
        }

        fun decodeJsString(raw: String?): String {
            if (raw == null || raw == "null") return ""
            return runCatching { JSONObject("{\"v\":$raw}").getString("v") }.getOrDefault("")
        }

        fun extractJsonToken(body: String): String {
            val key = "\"token\""
            val at = body.indexOf(key)
            if (at < 0) return ""
            val colon = body.indexOf(':', at + key.length)
            if (colon < 0) return ""
            val openQuote = body.indexOf('"', colon + 1)
            if (openQuote < 0) return ""
            val closeQuote = body.indexOf('"', openQuote + 1)
            if (closeQuote < 0) return ""
            val raw = body.substring(openQuote + 1, closeQuote)
            val out = StringBuilder(raw.length)
            var i = 0
            while (i < raw.length) {
                if (raw[i] == '\\' && i + 1 < raw.length) {
                    out.append(raw[i + 1])
                    i += 2
                } else {
                    out.append(raw[i])
                    i++
                }
            }
            return out.toString()
        }

        fun readCookieToken(url: String): String {
            val cookies = CookieManager.getInstance().getCookie(url) ?: return ""
            for (part in cookies.split(';')) {
                val eq = part.indexOf('=')
                if (eq > 0 && part.substring(0, eq).trim() == "ltoken") {
                    val value = part.substring(eq + 1).trim()
                    if (value.isNotEmpty()) return value
                }
            }
            return ""
        }

        fun isGrowtopiaHost(url: String): Boolean =
            url.contains("growtopiagame.com") || url.contains("growtopia1.com")

        fun probeCurrentPage(url: String) {
            if (finished || url.isBlank() || url == "about:blank") return
            if (url.contains("accounts.google.com")) {
                webView.evaluateJavascript(CHOOSE_ACCOUNT_SCRIPT, null)
                if (email.isNotEmpty() && !emailTyped) {
                    val quoted = JSONObject.quote(email)
                    val script = "var SYLPHE_EMAIL=$quoted;\n$EMAIL_TYPE_TAIL"
                    webView.evaluateJavascript(script) { res ->
                        val outcome = decodeJsString(res)
                        if (outcome == "typing" || outcome == "filled") emailTyped = true
                    }
                }
                return
            }
            if (!isGrowtopiaHost(url)) return

            val creationForm = url.contains("/player/growid/logon-name/") &&
                !url.contains("/logon-name/validate/")
            if (creationForm) {
                if (suggestedAccountName.isNotEmpty() && !nameSubmitted) {
                    nameSubmitted = true
                    val quotedName = JSONObject.quote(suggestedAccountName)
                    val script = """(function(){
var f=document.getElementById('loginForm')
||document.querySelector('form[action*="logon-name"]')
||document.getElementsByTagName('form')[0];
if(!f){return 'noform';}
var e=document.getElementById('login-name')||document.querySelector('input[name=logonName]');
if(!e){e=f.querySelector('input[type=text],input:not([type])');}
if(!e){return 'noinput';}
e.value=$quotedName;
f.submit();
return 'submitted';})()"""
                    webView.evaluateJavascript(script) { res ->
                        if (decodeJsString(res) == "submitted") {
                            resolvedAccountName = suggestedAccountName
                        }
                    }
                }
                return
            }

            webView.evaluateJavascript(PAGE_TEXT_PROBE) { res ->
                if (finished) return@evaluateJavascript
                val body = decodeJsString(res)
                val token = extractJsonToken(body)
                if (token.isNotEmpty()) {
                    succeed(token)
                    return@evaluateJavascript
                }
                val cookieToken = readCookieToken(url)
                if (cookieToken.isNotEmpty()) {
                    succeed(cookieToken)
                }
            }
        }

        val poll = object : Runnable {
            override fun run() {
                if (finished || !dialog.isShowing) return
                val url = webView.url ?: ""
                if (isGrowtopiaHost(url)) probeCurrentPage(url)
                handler.postDelayed(this, 500)
            }
        }

        val cm = CookieManager.getInstance()
        cm.setAcceptCookie(true)
        cm.setAcceptThirdPartyCookies(webView, true)
        cm.removeAllCookies {
            cm.flush()
            if (finished) return@removeAllCookies
            webView.settings.apply {
                javaScriptEnabled = true
                domStorageEnabled = true
                databaseEnabled = true
                useWideViewPort = true
                loadWithOverviewMode = true
                setSupportZoom(true)
                builtInZoomControls = true
                displayZoomControls = false
                // Strip "; wv" so accounts.google.com does not block WebView with disallowed_useragent.
                val defaultUa = WebSettings.getDefaultUserAgent(activity)
                userAgentString = defaultUa.replace("; wv)", ")").replace(Regex("Version/\\S+\\s*"), "")
            }
            webView.webChromeClient = object : WebChromeClient() {
                override fun onProgressChanged(view: WebView?, newProgress: Int) {
                    progress.progress = newProgress
                }
            }
            webView.webViewClient = object : WebViewClient() {
                override fun shouldOverrideUrlLoading(view: WebView?, request: WebResourceRequest?): Boolean {
                    val target = request?.url?.toString().orEmpty()
                    if (target.startsWith("http://") || target.startsWith("https://")) {
                        return false
                    }
                    return true
                }

                override fun onPageFinished(view: WebView?, url: String?) {
                    val current = url.orEmpty()
                    statusBar.text = when {
                        current.contains("accounts.google.com") -> "Sign in with your Google account"
                        isGrowtopiaHost(current) -> "Completing Growtopia sign-in..."
                        current.isNotEmpty() -> current
                        else -> "Loading..."
                    }
                    if (current.isNotEmpty()) probeCurrentPage(current)
                }
            }
            webView.loadUrl(startUrl)
            handler.postDelayed(poll, 500)
        }

        dialog.setOnCancelListener { failOrCancel(null) }
        dialog.setOnDismissListener {
            if (!finished) failOrCancel(null)
        }
        dialog.show()
        dialog.window?.apply {
            clearFlags(WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or WindowManager.LayoutParams.FLAG_ALT_FOCUSABLE_IM)
            setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE)
            val dm = activity.resources.displayMetrics
            setLayout((dm.widthPixels * 0.94f).toInt(), (dm.heightPixels * 0.85f).toInt())
            setGravity(Gravity.CENTER)
        }
    }
}
