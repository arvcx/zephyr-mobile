package com.zephyr.mobile

/** Fixed descriptions only: never display server text that may contain credentials. */
internal object BotErrorMessages {
    fun describe(code: Int): String = when (code) {
        300 -> "Could not create a network connection"
        301, 302, 303, 304, 305 -> "Network connection or DNS failed"
        306, 307 -> "The server returned an unexpected response"
        308, 309 -> "Secure connection or certificate verification failed"
        310, 311, 312 -> "Could not connect to the game server"
        313 -> "SOCKS5 proxy negotiation failed"
        402, 403, 405 -> "Proxy is unreachable or disconnected"
        404 -> "Proxy connection limit reached"
        502, 503 -> "Login failed or was refused"
        504 -> "Login session expired"
        505 -> "Bot disconnected"
        506 -> "Bot is not ready for this action"
        510 -> "Account credentials are missing"
        512 -> "Please wait before trying this action again"
        513 -> "Bot is already in that world"
        600, 601, 602 -> "World data could not be loaded"
        603 -> "Item data could not be loaded"
        800, 801 -> "License verification failed"
        802 -> "License expired"
        803, 804, 805, 806 -> "License does not authorize this session"
        807 -> "License server could not be reached"
        808 -> "License bot limit reached"
        902 -> "Invalid input"
        906 -> "A previous attempt is still running"
        else -> "Operation failed"
    }
}
