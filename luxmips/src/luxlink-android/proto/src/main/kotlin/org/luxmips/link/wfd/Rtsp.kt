// SPDX-License-Identifier: GPL-2.0-only
// RTSP messages and a stream reader for the Wi-Fi Display exchange.
package org.luxmips.link.wfd

import java.io.IOException
import java.io.InputStream

/** One RTSP message (request or reply). Header names are matched case-insensitively. */
class RtspMessage(val startLine: String, val headers: List<Pair<String, String>>, val body: String) {
    val isReply get() = startLine.startsWith("RTSP/")
    val method get() = if (isReply) "" else startLine.substringBefore(' ')
    val uri get() = if (isReply) "" else startLine.split(' ').getOrElse(1) { "" }
    val status get() = if (isReply) startLine.split(' ').getOrNull(1)?.toIntOrNull() ?: 0 else 0
    val cseq get() = header("CSeq")?.trim()?.toIntOrNull() ?: -1

    fun header(name: String): String? = headers.firstOrNull { it.first.equals(name, ignoreCase = true) }?.second

    /** The body's "name: value" lines (text/parameters). */
    fun params(): Map<String, String> = parseParams(body)

    override fun toString() = buildString {
        append(startLine).append("\r\n")
        for ((k, v) in headers) append(k).append(": ").append(v).append("\r\n")
        if (body.isNotEmpty()) {
            if (headers.none { it.first.equals("Content-Type", true) }) append("Content-Type: text/parameters\r\n")
            append("Content-Length: ").append(body.toByteArray().size).append("\r\n")
        }
        append("\r\n").append(body)
    }

    companion object {
        fun parseParams(body: String): Map<String, String> {
            val m = LinkedHashMap<String, String>()
            for (line in body.split("\r\n", "\n")) {
                if (line.isBlank()) continue
                val c = line.indexOf(':')
                if (c < 0) m[line.trim()] = "" else m[line.substring(0, c).trim()] = line.substring(c + 1).trim()
            }
            return m
        }

        fun request(method: String, uri: String, cseq: Int, headers: List<Pair<String, String>> = emptyList(), body: String = "") =
            RtspMessage("$method $uri RTSP/1.0", listOf("CSeq" to cseq.toString()) + headers, body)

        fun reply(cseq: Int, headers: List<Pair<String, String>> = emptyList(), body: String = "", code: Int = 200, reason: String = "OK") =
            RtspMessage("RTSP/1.0 $code $reason", listOf("CSeq" to cseq.toString()) + headers, body)
    }
}

/** Reads RTSP messages from a stream (headers up to an empty line, then Content-Length bytes). */
class RtspReader(private val input: InputStream) {
    private val buf = java.io.ByteArrayOutputStream()

    /** The next message, or null at end of stream. */
    fun next(): RtspMessage? {
        val head = readHead() ?: return null
        val lines = head.split("\r\n", "\n").filter { it.isNotEmpty() }
        if (lines.isEmpty()) return next()
        val headers = lines.drop(1).mapNotNull { l ->
            val c = l.indexOf(':')
            if (c <= 0) null else l.substring(0, c).trim() to l.substring(c + 1).trim()
        }
        val len = headers.firstOrNull { it.first.equals("Content-Length", true) }?.second?.toIntOrNull() ?: 0
        if (len < 0 || len > 65536) throw IOException("RTSP body of $len bytes")
        val body = ByteArray(len)
        var got = 0
        while (got < len) {
            val r = input.read(body, got, len - got)
            if (r < 0) throw IOException("RTSP body cut short")
            got += r
        }
        return RtspMessage(lines[0], headers, String(body, Charsets.UTF_8))
    }

    private fun readHead(): String? {
        buf.reset()
        var state = 0                                    // matches of \r\n\r\n (or \n\n)
        while (true) {
            val c = input.read()
            if (c < 0) return if (buf.size() == 0) null else throw IOException("RTSP header cut short")
            buf.write(c)
            if (buf.size() > 16384) throw IOException("RTSP header too long")
            state = when {
                c == '\n'.code && (state == 1 || state == 3) -> state + 1
                c == '\n'.code && state == 0 -> 2        // bare \n line ending
                c == '\n'.code && state == 2 -> 4
                c == '\r'.code && (state == 0 || state == 2) -> state + 1
                else -> 0
            }
            if (state == 4) {
                val s = buf.toString(Charsets.UTF_8.name())
                if (s.isBlank()) { buf.reset(); state = 0; continue }   // stray empty lines between messages
                return s
            }
        }
    }
}
