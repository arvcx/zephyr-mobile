package com.zephyr.mobile

internal object CollectBlacklist {
    fun parse(input: String): List<Int> {
        if (input.isBlank()) return emptyList()
        val parts = input.split(',')
        require(parts.size <= 256)
        return parts.map { part ->
            val value = part.trim()
            require(value.isNotEmpty() && value.all { it in '0'..'9' })
            val id = value.toIntOrNull()
            require(id != null && id in 1..65535)
            id
        }.distinct()
    }
}
