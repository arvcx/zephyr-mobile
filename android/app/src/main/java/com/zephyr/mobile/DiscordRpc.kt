package com.zephyr.mobile

import android.util.Base64
import android.util.Log
import org.json.JSONArray
import org.json.JSONObject
import java.io.InputStream
import java.io.OutputStream
import java.net.SocketTimeoutException
import java.security.SecureRandom
import javax.net.ssl.SSLSocket
import javax.net.ssl.SSLSocketFactory

/**
 * Discord Rich Presence over the gateway, the mobile counterpart of the
 * desktop client's local IPC presence. Android has no local IPC listener to
 * talk to, so presence is published by a bot the user owns: Settings stores
 * that bot's token (in the encrypted vault) plus its application id, and this
 * controller maintains the gateway session — IDENTIFY, heartbeat, and a
 * PRESENCE_UPDATE whose activity text follows the live bot count.
 *
 * With no app id / token configured (the default, like desktop's empty
 * `discord.app_id`) nothing connects and nothing is shown.
 */
internal object DiscordRpc {
    private const val TAG = "DiscordRpc"
    private const val HOST = "gateway.discord.gg"

    @Volatile private var running = false
    @Volatile private var socket: SSLSocket? = null
    @Volatile private var output: OutputStream? = null
    @Volatile private var thread: Thread? = null
    @Volatile private var heartbeatThread: Thread? = null
    @Volatile private var connected = false
    @Volatile private var sequence: Int? = null
    @Volatile private var activity: JSONObject = activityJson(0)
    private val startMs = System.currentTimeMillis()
    private val random = SecureRandom()

    /** Human-readable state for the Settings card. Never includes secrets. */
    @Volatile var statusText: String = "Not configured"
        private set

    private fun activityJson(liveBots: Int): JSONObject = JSONObject().apply {
        put("name", "Zephyr")
        put("details", if (liveBots == 1) "1 bot session active" else "$liveBots bot sessions active")
        put("state", "Monitoring fleet")
        put("type", 0)
        put("timestamps", JSONObject().put("start", startMs))
    }

    /** Start, restart, or stop to match the saved settings. Safe from any thread. */
    fun apply(appId: String, token: String, enabled: Boolean) {
        val want = enabled && appId.isNotBlank() && token.isNotBlank()
        if (!want) {
            stop()
            statusText = "Not configured"
            return
        }
        synchronized(this) {
            if (running) return
            running = true
            statusText = "Connecting…"
            thread = Thread({ loop(appId.trim(), token.trim()) }, "discord-rpc").apply {
                isDaemon = true
                start()
            }
        }
    }

    fun restore(vaultData: VaultData) {
        apply(vaultData.discordAppId, vaultData.discordBotToken, vaultData.discordEnabled)
    }

    fun stop() {
        synchronized(this) {
            running = false
            connected = false
            closeSocket()
            heartbeatThread?.interrupt()
            heartbeatThread = null
            thread?.interrupt()
            thread = null
        }
    }

    /** Called by the foreground service when the live count changes. */
    fun setActivity(liveBots: Int) {
        activity = activityJson(liveBots)
        if (connected) sendPresence()
    }

    private fun loop(appId: String, token: String) {
        var backoffMs = 1000L
        while (running) {
            try {
                connectOnce(appId, token)
                backoffMs = 1000L
            } catch (error: Exception) {
                if (!running) break
                statusText = "Reconnecting… (${error.javaClass.simpleName})"
                Log.w(TAG, "gateway session ended: ${error.javaClass.simpleName}: ${error.message}")
                closeSocket()
                connected = false
                try {
                    Thread.sleep(backoffMs)
                } catch (_: InterruptedException) {
                    break
                }
                backoffMs = (backoffMs * 2).coerceAtMost(60_000L)
            }
        }
    }

    private fun closeSocket() {
        runCatching { socket?.close() }
        socket = null
        output = null
    }

    private fun connectOnce(appId: String, token: String) {
        val raw = (SSLSocketFactory.getDefault().createSocket(HOST, 443) as SSLSocket).apply {
            readTimeoutMs()
            startHandshake()
        }
        socket = raw
        val outputStream = raw.outputStream
        output = outputStream
        val input = raw.inputStream

        // WebSocket upgrade.
        val key = ByteArray(16).also { random.nextBytes(it) }
        val upgrade = buildString {
            append("GET /?v=10 HTTP/1.1\r\n")
            append("Host: $HOST\r\n")
            append("Upgrade: websocket\r\n")
            append("Connection: Upgrade\r\n")
            append("Sec-WebSocket-Key: ${Base64.encodeToString(key, Base64.NO_WRAP)}\r\n")
            append("Sec-WebSocket-Version: 13\r\n\r\n")
        }.toByteArray(Charsets.UTF_8)
        outputStream.write(upgrade)
        outputStream.flush()
        val headers = readHttpHeaders(input)
        if (!headers.contains("101")) {
            throw IllegalStateException("gateway upgrade refused: ${headers.lineSequence().firstOrNull() ?: "empty reply"}")
        }

        var heartbeatMs = 30_000L
        while (running) {
            val (opcode, payload) = readFrame(input)
            when (opcode) {
                8 -> throw IllegalStateException("gateway closed the session")
                9 -> sendFrame(10, payload) // ping -> pong
                1 -> {
                    val json = runCatching { JSONObject(payload) }.getOrNull() ?: continue
                    when (json.optInt("op")) {
                        10 -> { // HELLO
                            heartbeatMs = json.optJSONObject("d")?.optLong("heartbeat_interval", 30_000L) ?: 30_000L
                            sendIdentify(appId, token)
                            startHeartbeat(heartbeatMs)
                        }
                        0 -> {
                            if (json.has("s") && !json.isNull("s")) sequence = json.optInt("s")
                            if (json.optString("t") == "READY") {
                                connected = true
                                statusText = "Connected"
                                Log.i(TAG, "gateway READY; presence published")
                                sendPresence()
                            }
                        }
                        11 -> Unit // heartbeat ACK
                        9 -> throw IllegalStateException("gateway invalidated the session")
                        7 -> throw IllegalStateException("gateway asked to reconnect")
                    }
                }
            }
        }
    }

    private fun SSLSocket.readTimeoutMs() {
        soTimeout = 45_000
    }

    private fun readHttpHeaders(input: InputStream): String {
        val out = StringBuilder()
        var matched = 0
        val endMarks = byteArrayOf('\r'.code.toByte(), '\n'.code.toByte(), '\r'.code.toByte(), '\n'.code.toByte())
        while (matched < 4) {
            val b = input.read()
            if (b < 0) break
            out.append(b.toChar())
            matched = if (b.toByte() == endMarks[matched]) matched + 1 else if (b == '\r'.code) 1 else 0
            if (out.length > 16 * 1024) break
        }
        return out.toString()
    }

    private fun readFrame(input: InputStream): Pair<Int, String> {
        val first = input.read()
        if (first < 0) throw IllegalStateException("gateway closed the stream")
        val opcode = first and 0x0F
        val second = input.read()
        if (second < 0) throw IllegalStateException("gateway closed the stream")
        val masked = second and 0x80 != 0
        var length = (second and 0x7F).toLong()
        when (length) {
            126L -> {
                val hi = input.read(); val lo = input.read()
                if (hi < 0 || lo < 0) throw IllegalStateException("truncated frame")
                length = (hi.toLong() shl 8) or lo.toLong()
            }
            127L -> {
                length = 0
                repeat(8) {
                    val b = input.read()
                    if (b < 0) throw IllegalStateException("truncated frame")
                    length = (length shl 8) or b.toLong()
                }
            }
        }
        val mask = if (masked) ByteArray(4).also { readFully(input, it) } else null
        val payload = ByteArray(length.toInt()).also { readFully(input, it) }
        if (mask != null) {
            for (i in payload.indices) payload[i] = (payload[i].toInt() xor mask[i % 4].toInt()).toByte()
        }
        return opcode to String(payload, Charsets.UTF_8)
    }

    private fun readFully(input: InputStream, buffer: ByteArray) {
        var offset = 0
        while (offset < buffer.size) {
            val read = input.read(buffer, offset, buffer.size - offset)
            if (read < 0) throw IllegalStateException("gateway closed the stream")
            offset += read
        }
    }

    private fun sendFrame(opcode: Int, payload: String) {
        val stream = output ?: return
        val data = payload.toByteArray(Charsets.UTF_8)
        val mask = ByteArray(4).also { random.nextBytes(it) }
        synchronized(stream) {
            stream.write(0x80 or opcode)
            when {
                data.size < 126 -> stream.write(0x80 or data.size)
                data.size < 65536 -> {
                    stream.write(0x80 or 126)
                    stream.write(data.size ushr 8)
                    stream.write(data.size and 0xFF)
                }
                else -> {
                    stream.write(0x80 or 127)
                    for (shift in 56 downTo 0 step 8) stream.write(((data.size.toLong() ushr shift) and 0xFF).toInt())
                }
            }
            stream.write(mask)
            for (i in data.indices) data[i] = (data[i].toInt() xor mask[i % 4].toInt()).toByte()
            stream.write(data)
            stream.flush()
        }
    }

    private fun sendIdentify(appId: String, token: String) {
        val identify = JSONObject().apply {
            put("op", 2)
            put("d", JSONObject().apply {
                put("token", token)
                put("intents", 0)
                put("properties", JSONObject().apply {
                    put("os", "Android")
                    put("browser", "Zephyr")
                    put("device", "Zephyr")
                })
                put("presence", presenceJson())
            })
        }
        sendFrame(1, identify.toString())
    }

    private fun presenceJson(): JSONObject = JSONObject().apply {
        put("since", JSONObject.NULL)
        put("activities", JSONArray().put(activity))
        put("status", "online")
        put("afk", false)
    }

    private fun sendPresence() {
        val payload = JSONObject().apply {
            put("op", 3)
            put("d", presenceJson())
        }
        runCatching { sendFrame(1, payload.toString()) }
    }

    private fun startHeartbeat(intervalMs: Long) {
        heartbeatThread?.interrupt()
        heartbeatThread = Thread({
            while (running && connected) {
                try {
                    Thread.sleep(intervalMs.coerceIn(1000L, 120_000L))
                } catch (_: InterruptedException) {
                    break
                }
                if (!running || !connected) break
                val beat = JSONObject().apply {
                    put("op", 1)
                    sequence?.let { put("d", it) } ?: put("d", JSONObject.NULL)
                }
                runCatching { sendFrame(1, beat.toString()) }
            }
        }, "discord-rpc-heartbeat").apply {
            isDaemon = true
            start()
        }
    }
}
