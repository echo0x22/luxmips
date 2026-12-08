// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.remote

import org.luxmips.link.util.readFully
import java.io.BufferedInputStream
import java.io.Closeable
import java.io.IOException
import java.io.InputStream
import java.net.InetSocketAddress
import java.net.Socket
import java.security.MessageDigest
import java.security.SecureRandom
import java.util.Base64

/**
 * A small RFC 6455 client: enough for luxremote (text frames, ping/pong, close; frames below
 * 64 KiB). Writes are synchronised, so any thread may send; one thread reads with [read].
 */
class WebSocket private constructor(private val socket: Socket, private val input: InputStream) : Closeable {
    companion object {
        private val rnd = SecureRandom()
        private const val GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

        /** Connect and upgrade. No Origin header: luxremote accepts programs that send none. */
        fun connect(host: String, port: Int, path: String = "/ws", timeoutMs: Int = 5000): WebSocket {
            val s = Socket()
            try {
                s.connect(InetSocketAddress(host, port), timeoutMs)
                s.tcpNoDelay = true
                s.soTimeout = timeoutMs
                val keyBytes = ByteArray(16).also { rnd.nextBytes(it) }
                val key = Base64.getEncoder().encodeToString(keyBytes)
                val hostHdr = if (host.contains(':')) "[$host]:$port" else "$host:$port"
                s.getOutputStream().write(("GET $path HTTP/1.1\r\nHost: $hostHdr\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n" +
                    "Sec-WebSocket-Key: $key\r\nSec-WebSocket-Version: 13\r\n\r\n").toByteArray())
                val inp = BufferedInputStream(s.getInputStream(), 16384)
                val head = StringBuilder()
                while (!head.endsWith("\r\n\r\n")) {
                    val c = inp.read()
                    if (c < 0) throw IOException("closed during the WebSocket handshake")
                    head.append(c.toChar())
                    if (head.length > 8192) throw IOException("handshake reply too long")
                }
                val status = head.lineSequence().first()
                if (!status.contains(" 101 ")) throw HandshakeException(status.trim())
                val want = Base64.getEncoder().encodeToString(
                    MessageDigest.getInstance("SHA-1").digest((key + GUID).toByteArray()))
                val accept = head.lineSequence().firstOrNull { it.startsWith("Sec-WebSocket-Accept:", true) }
                    ?.substringAfter(':')?.trim()
                if (accept != want) throw IOException("bad Sec-WebSocket-Accept")
                s.soTimeout = 0
                return WebSocket(s, inp)
            } catch (e: IOException) {
                s.close()
                throw e
            }
        }
    }

    class HandshakeException(val status: String) : IOException("WebSocket refused: $status") {
        val code: Int get() = status.split(' ').getOrNull(1)?.toIntOrNull() ?: 0
    }

    sealed class Frame {
        class Text(val text: String) : Frame()
        class Binary(val data: ByteArray) : Frame()
        object Close : Frame()
    }

    private val out = socket.getOutputStream()
    private val wlock = Any()
    @Volatile var closed = false; private set

    var readTimeoutMs: Int
        get() = socket.soTimeout
        set(v) { socket.soTimeout = v }

    fun sendText(text: String) = send(1, text.toByteArray(Charsets.UTF_8))

    fun send(op: Int, data: ByteArray) {
        val mask = ByteArray(4).also { rnd.nextBytes(it) }
        val n = data.size
        val hdr = when {
            n < 126 -> byteArrayOf((0x80 or op).toByte(), (0x80 or n).toByte())
            n < 65536 -> byteArrayOf((0x80 or op).toByte(), (0x80 or 126).toByte(), (n ushr 8).toByte(), n.toByte())
            else -> throw IOException("frame too large")
        }
        val f = ByteArray(hdr.size + 4 + n)
        System.arraycopy(hdr, 0, f, 0, hdr.size)
        System.arraycopy(mask, 0, f, hdr.size, 4)
        for (i in 0 until n) f[hdr.size + 4 + i] = (data[i].toInt() xor mask[i and 3].toInt()).toByte()
        synchronized(wlock) {
            if (closed) throw IOException("WebSocket closed")
            out.write(f)
            out.flush()
        }
    }

    /** The next text, binary or close frame (pings are answered here). */
    fun read(): Frame {
        val h = ByteArray(2)
        while (true) {
            input.readFully(h)
            val op = h[0].toInt() and 15
            var len = (h[1].toInt() and 127).toLong()
            if (len == 126L) { val e = ByteArray(2); input.readFully(e); len = (((e[0].toInt() and 255) shl 8) or (e[1].toInt() and 255)).toLong() }
            else if (len == 127L) { val e = ByteArray(8); input.readFully(e); len = e.fold(0L) { a, b -> (a shl 8) or (b.toLong() and 255) } }
            if (len > (4 shl 20)) throw IOException("frame of $len bytes")
            val masked = h[1].toInt() and 0x80 != 0
            val mask = if (masked) ByteArray(4).also { input.readFully(it) } else null
            val data = ByteArray(len.toInt())
            input.readFully(data)
            if (mask != null) for (i in data.indices) data[i] = (data[i].toInt() xor mask[i and 3].toInt()).toByte()
            when (op) {
                1 -> return Frame.Text(String(data, Charsets.UTF_8))
                2 -> return Frame.Binary(data)
                8 -> { closed = true; return Frame.Close }
                9 -> send(10, data)
                else -> { }                                      // pong, continuation (not used by the server)
            }
        }
    }

    override fun close() {
        synchronized(wlock) {
            if (!closed) try { out.write(byteArrayOf(0x88.toByte(), 0x80.toByte(), 0, 0, 0, 0)) } catch (_: IOException) { }
            closed = true
        }
        try { socket.close() } catch (_: IOException) { }
    }
}
