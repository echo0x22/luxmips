// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.util

/** One logging hook for the whole module: the app routes it to android.util.Log, tools to stderr. */
object Log {
    fun interface Sink { fun line(level: Char, tag: String, msg: String) }

    @Volatile var sink: Sink = Sink { level, tag, msg ->
        System.err.println("%tT.%<tL %c/%s: %s".format(System.currentTimeMillis(), level, tag, msg))
    }
    @Volatile var verbose = false

    fun d(tag: String, msg: String) { if (verbose) sink.line('D', tag, msg) }
    fun i(tag: String, msg: String) = sink.line('I', tag, msg)
    fun w(tag: String, msg: String) = sink.line('W', tag, msg)
    fun e(tag: String, msg: String, t: Throwable? = null) =
        sink.line('E', tag, if (t == null) msg else "$msg: $t")
}

/** Monotonic microseconds, the one clock for every timestamp we send (System.nanoTime base). */
fun nowUs(): Long = System.nanoTime() / 1000
