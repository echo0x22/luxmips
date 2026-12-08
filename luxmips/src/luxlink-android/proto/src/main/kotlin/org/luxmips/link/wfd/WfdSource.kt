// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.wfd

import org.luxmips.link.util.Log
import java.io.Closeable
import java.io.IOException
import java.net.InetAddress
import java.net.Socket
import java.util.concurrent.atomic.AtomicBoolean

/**
 * The source side of the Wi-Fi Display RTSP exchange (WFD R1, 6.4), over a connection the sink
 * opened to us:
 *
 *   M1 OPTIONS ->            <- M2 OPTIONS          M3 GET_PARAMETER -> (the sink's capabilities)
 *   M4 SET_PARAMETER -> (our choice)                M5 SET_PARAMETER trigger SETUP ->
 *   <- M6 SETUP (its RTP port)   <- M7 PLAY: stream  M16 GET_PARAMETER keep-alive every 20 s
 *   <- SET_PARAMETER wfd_idr_request: a key frame   M5 trigger TEARDOWN -> <- TEARDOWN
 *
 * [run] blocks on the caller's thread until the session ends; [Listener.onEnd] is called once.
 */
class WfdSource(
    private val socket: Socket,
    private val prefs: WfdPrefs,
    private val listener: Listener,
    private val keepAliveMs: Long = 20_000,
) : Closeable {
    interface Listener {
        /** The negotiated format, before it is sent in M4: the app may lower it (encoder limits). */
        fun onChoice(choice: WfdChoice): WfdChoice = choice
        fun onPlay(sink: InetAddress, rtpPort: Int, choice: WfdChoice)
        fun onPause() {}
        fun onIdrRequest()
        fun onEnd(reason: String)
    }

    enum class State { CONNECTED, CAPS, NEGOTIATED, SETUP, PLAYING, PAUSED, ENDED }

    companion object {
        private const val TAG = "WfdSource"
        const val PUBLIC = "org.wfa.wfd1.0, SETUP, TEARDOWN, PLAY, PAUSE, GET_PARAMETER, SET_PARAMETER"
        val M3_QUERY = listOf(
            "wfd_video_formats", "wfd_audio_codecs", "wfd_client_rtp_ports", "wfd_display_edid",
            "wfd_content_protection", "wfd_idr_request_capability", "wfd_uibc_capability",
            "wfd_coupled_sink", "wfd_standby_resume_capability", "microsoft_cursor",
        )
    }

    @Volatile var state = State.CONNECTED; private set
    @Volatile var choice: WfdChoice? = null; private set
    @Volatile var sinkCaps: Map<String, String> = emptyMap(); private set
    val sessionId = "%08d".format((Math.random() * 1e8).toLong())
    var idrRequests = 0; private set

    private val out = socket.getOutputStream()
    private val lock = Any()
    private var cseq = 1
    private val pending = HashMap<Int, String>()
    private val ended = AtomicBoolean()
    @Volatile private var lastRx = System.currentTimeMillis()
    @Volatile private var keepAliveSentAt = 0L
    private var keepAlive: Thread? = null
    private val presentationUrl = "rtsp://${socket.localAddress.hostAddress}/wfd1.0/streamid=0"

    private fun send(m: RtspMessage) {
        val text = m.toString()
        Log.d(TAG, "-> " + text.replace("\r\n", " | "))
        synchronized(lock) { out.write(text.toByteArray()); out.flush() }
    }

    private fun request(method: String, uri: String, kind: String, body: String = "", extra: List<Pair<String, String>> = emptyList()) {
        val h = ArrayList(extra)
        if (state >= State.SETUP && state != State.ENDED) h.add("Session" to sessionId)
        val c: Int
        synchronized(lock) { c = cseq++; pending[c] = kind }
        send(RtspMessage.request(method, uri, c, h, body))
    }

    private fun reply(cseq: Int, extra: List<Pair<String, String>> = emptyList()) = send(RtspMessage.reply(cseq, extra))

    fun run() {
        try {
            socket.tcpNoDelay = true
            request("OPTIONS", "*", "M1", extra = listOf("Require" to "org.wfa.wfd1.0"))
            val reader = RtspReader(socket.getInputStream())
            while (state != State.ENDED) {
                val m = reader.next() ?: return end("the sink closed the connection")
                lastRx = System.currentTimeMillis()
                Log.d(TAG, "<- " + m.startLine + " " + m.body.replace("\r\n", " | "))
                if (m.isReply) onReply(m) else onRequest(m)
            }
        } catch (e: IOException) {
            end(if (ended.get()) "closed" else "connection lost: ${e.message}")
        } finally {
            end("closed")
        }
    }

    private fun onReply(m: RtspMessage) {
        val kind = synchronized(lock) { pending.remove(m.cseq) } ?: return
        if (m.status != 200) Log.w(TAG, "sink answered ${m.status} to $kind")
        when (kind) {
            "M3" -> {
                sinkCaps = m.params()
                Log.i(TAG, "sink capabilities: " + sinkCaps.entries.joinToString("; ") { "${it.key}=${it.value}" })
                val c = listener.onChoice(WfdChooser.choose(sinkCaps, prefs))
                choice = c
                state = State.NEGOTIATED
                val body = buildString {
                    append("wfd_video_formats: ").append(c.videoLine).append("\r\n")
                    append("wfd_audio_codecs: ").append(c.audioLine ?: "none").append("\r\n")
                    append("wfd_presentation_URL: ").append(presentationUrl).append(" none\r\n")
                    append("wfd_client_rtp_ports: RTP/AVP/UDP;unicast ").append(c.rtpPort).append(" 0 mode=play\r\n")
                }
                Log.i(TAG, "chose ${c.mode.width}x${c.mode.height}p${c.mode.fps} profile ${if (c.highProfile) "CHP" else "CBP"} " +
                    "level ${c.level} audio ${c.audio}, RTP port ${c.rtpPort}")
                request("SET_PARAMETER", "rtsp://localhost/wfd1.0", "M4", body)
            }
            "M4" -> if (m.status == 200) request("SET_PARAMETER", "rtsp://localhost/wfd1.0", "M5", "wfd_trigger_method: SETUP\r\n")
                    else end("the sink refused our format (${m.status})")
            "keepalive" -> keepAliveSentAt = 0
        }
    }

    private fun onRequest(m: RtspMessage) {
        when (m.method) {
            "OPTIONS" -> {
                reply(m.cseq, listOf("Public" to PUBLIC))
                if (state == State.CONNECTED) {
                    state = State.CAPS
                    request("GET_PARAMETER", "rtsp://localhost/wfd1.0", "M3", M3_QUERY.joinToString("\r\n", postfix = "\r\n"))
                }
            }
            "SETUP" -> {
                val c = choice ?: return reply(m.cseq)
                val port = m.header("Transport")?.let { Regex("client_port=(\\d+)").find(it)?.groupValues?.get(1)?.toIntOrNull() } ?: c.rtpPort
                choice = c.copy(rtpPort = port)
                state = State.SETUP
                reply(m.cseq, listOf(
                    "Session" to "$sessionId;timeout=30",
                    "Transport" to "RTP/AVP/UDP;unicast;client_port=$port;server_port=5000-5001",
                ))
                Log.i(TAG, "SETUP: RTP to ${socket.inetAddress.hostAddress}:$port")
            }
            "PLAY" -> {
                reply(m.cseq, listOf("Session" to sessionId))
                val c = choice ?: return
                val was = state
                state = State.PLAYING
                if (was != State.PLAYING) {
                    startKeepAlive()
                    listener.onPlay(socket.inetAddress, c.rtpPort, c)
                }
            }
            "PAUSE" -> {
                reply(m.cseq, listOf("Session" to sessionId))
                state = State.PAUSED
                listener.onPause()
            }
            "SET_PARAMETER" -> {
                reply(m.cseq)
                if (m.body.contains("wfd_idr_request")) {
                    idrRequests++
                    listener.onIdrRequest()
                }
            }
            "TEARDOWN" -> {
                reply(m.cseq, listOf("Session" to sessionId))
                end("the sink ended the session")
            }
            else -> reply(m.cseq)
        }
    }

    private fun startKeepAlive() {
        if (keepAlive != null) return
        keepAlive = Thread({
            try {
                while (!ended.get()) {
                    Thread.sleep(500)
                    val now = System.currentTimeMillis()
                    val sent = keepAliveSentAt
                    // Generous: on busy Wi-Fi the sink-to-phone direction can stall for many seconds
                    // (TCP backing off) while the picture still flows; only a long silence ends it.
                    if (sent != 0L && now - sent > 25_000) return@Thread end("the sink stopped answering")
                    if (sent == 0L && now - lastRx >= keepAliveMs) {
                        keepAliveSentAt = now
                        request("GET_PARAMETER", "rtsp://localhost/wfd1.0", "keepalive")
                    }
                }
            } catch (_: InterruptedException) {
            } catch (e: IOException) {
                end("keep-alive failed: ${e.message}")
            }
        }, "wfd-keepalive").apply { isDaemon = true; start() }
    }

    /** Ask the sink to end the session (it answers with TEARDOWN); closes after 2 s anyway. */
    fun triggerTeardown() {
        if (ended.get()) return
        try {
            request("SET_PARAMETER", "rtsp://localhost/wfd1.0", "teardown", "wfd_trigger_method: TEARDOWN\r\n")
        } catch (e: IOException) {
            return end("teardown: ${e.message}")
        }
        Thread({
            Thread.sleep(2000)
            end("teardown timed out")
        }, "wfd-teardown").apply { isDaemon = true; start() }
    }

    private fun end(reason: String) {
        if (!ended.compareAndSet(false, true)) return
        state = State.ENDED
        Log.i(TAG, "session ended: $reason")
        keepAlive?.interrupt()
        try { socket.close() } catch (_: IOException) { }
        listener.onEnd(reason)
    }

    override fun close() = end("closed by us")
}
