package com.zephyr.mobile

import java.util.concurrent.CompletableFuture

/** Tracks starts until each caller has either created its bot or abandoned the attempt. */
internal class ServiceStartGate {
    private val lock = Any()
    private val active = mutableSetOf<CompletableFuture<Boolean>>()
    private val waiters = mutableSetOf<CompletableFuture<Boolean>>()

    fun reserve(): CompletableFuture<Boolean> = CompletableFuture<Boolean>().also {
        synchronized(lock) { active.add(it); waiters.add(it) }
    }
    fun signal(ready: Boolean) {
        val pending = synchronized(lock) { waiters.toList().also { waiters.clear() } }
        pending.forEach { it.complete(ready) }
    }
    fun fail(ticket: CompletableFuture<Boolean>) {
        synchronized(lock) { waiters.remove(ticket) }
        ticket.complete(false)
    }
    fun release(ticket: CompletableFuture<Boolean>) {
        synchronized(lock) { waiters.remove(ticket); active.remove(ticket) }
    }
    fun hasPending(): Boolean = synchronized(lock) { active.isNotEmpty() }
}
