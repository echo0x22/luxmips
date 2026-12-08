// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.wfd

import org.luxmips.link.ts.RtpTsPacketizer
import org.luxmips.link.ts.TsMuxer
import org.luxmips.link.util.Log
import org.luxmips.link.util.PacingStats
import org.luxmips.link.util.nowUs
import java.io.Closeable
import java.io.IOException
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.SocketTimeoutException
import java.security.SecureRandom
import java.util.concurrent.atomic.AtomicBoolean

/**
 * A complete Miracast source: RTSP server for the sink, MS-MICE start on a LAN (or plain listening
 * on a Wi-Fi Direct group), and the media path H.264 + audio -> MPEG-TS -> RTP/UDP.
 *
 * The capture side (Android MediaCodec, or a file on the laptop) calls [sendVideo] and [sendAudio]
 * from its own threads; frames before PLAY are dropped. Timestamps are monotonic microseconds
 * ([nowUs]) of the moment of capture, the same clock for audio and video.
 */
class MiracastSender(private val cfg: Config, private val events: Events) : Closeable {
    data class Config(
        /** The sink for MS-MICE (LAN). Null: just listen (Wi-Fi Direct, or a sink started with --connect). */
        val miceHost: String?,
        val name: String,
        val prefs: WfdPrefs = WfdPrefs(),
        val rtspPort: Int = 7236,
        val bindAddress: InetAddress? = null,
        /** How long the sink's user may take to press OK. */
        val acceptTimeoutMs: Int = 60_000,
        /** PTS = capture time + this: room for a sink that plays by the clock (luxmiracast does not wait). */
        val ptsDelayUs: Long = 50_000,
        val sourceId: ByteArray = ByteArray(16).also { SecureRandom().nextBytes(it) },
        val sendBufferBytes: Int = 1 shl 20,
        val micePort: Int = MiceClient.PORT,
        /** Also send our address in SOURCE_READY (LuxLink TLV 0x80) for sinks behind client-rewriting access points. */
        val tellAddress: Boolean = false,
    )

    interface Events {
        fun onStatus(status: Status, detail: String = "") {}
        /** The negotiated stream, before it is announced; return a lower one if the encoder needs it. */
        fun onFormat(choice: WfdChoice): WfdChoice = choice
        /** The sink plays: start (or restart) the encoders for [choice], beginning with a key frame. */
        fun onStartMedia(choice: WfdChoice)
        fun onIdrRequest()
        fun onPause() {}
        fun onEnd(reason: String)
    }

    enum class Status { LISTENING, ASKING, NEGOTIATING, PLAYING, ENDED }

    data class Stats(
        val videoFrames: Long, val audioFrames: Long, val datagrams: Long, val bytes: Long,
        val keyFrames: Long, val idrRequests: Int, val dropped: Long, val pacing: PacingStats.Window?,
    )

    companion object { private const val TAG = "Miracast" }

    private val stopped = AtomicBoolean()
    private var server: ServerSocket? = null
    private var mice: MiceClient? = null
    @Volatile private var source: WfdSource? = null
    @Volatile private var media: Media? = null
    @Volatile var choice: WfdChoice? = null; private set
    private var thread: Thread? = null
    private val pacing = PacingStats()
    @Volatile private var keyFrames = 0L
    @Volatile private var dropped = 0L
    @Volatile var lastWindow: PacingStats.Window? = null; private set

    private class Media(val udp: DatagramSocket, val mux: TsMuxer, val rtp: RtpTsPacketizer, val t0: Long)

    fun start() {
        thread = Thread(::runSession, "miracast-session").apply { isDaemon = true; start() }
    }

    private fun runSession() {
        var reason = "stopped"
        try {
            val ss = ServerSocket()
            ss.reuseAddress = true
            try {
                ss.bind(InetSocketAddress(cfg.bindAddress, cfg.rtspPort))
            } catch (e: IOException) {
                ss.bind(InetSocketAddress(cfg.bindAddress, 0))        // 7236 busy: any port (MICE carries it)
            }
            server = ss
            events.onStatus(Status.LISTENING, "RTSP on ${ss.localPort}")
            cfg.miceHost?.let { host ->
                mice = MiceClient.announce(host, cfg.name, ss.localPort, cfg.sourceId, port = cfg.micePort, tellAddress = cfg.tellAddress)
                events.onStatus(Status.ASKING, host)
                Log.i(TAG, "SOURCE_READY sent to $host:${MiceClient.PORT}, RTSP port ${ss.localPort}")
            }
            ss.soTimeout = cfg.acceptTimeoutMs
            val sock = try { ss.accept() } catch (e: SocketTimeoutException) {
                throw IOException("the projector did not connect (not accepted on its screen?)")
            }
            ss.close()
            if (stopped.get()) { sock.close(); return }
            Log.i(TAG, "sink connected from ${sock.inetAddress.hostAddress}")
            events.onStatus(Status.NEGOTIATING, sock.inetAddress.hostAddress)
            val src = WfdSource(sock, cfg.prefs, object : WfdSource.Listener {
                override fun onChoice(choice: WfdChoice) = events.onFormat(choice).also { this@MiracastSender.choice = it }
                override fun onPlay(sink: InetAddress, rtpPort: Int, choice: WfdChoice) = play(sink, rtpPort, choice)
                override fun onPause() = events.onPause()
                override fun onIdrRequest() {
                    Log.i(TAG, "IDR request from the sink")
                    events.onIdrRequest()
                }
                override fun onEnd(reason: String) { sessionEnd = reason }
            })
            source = src
            if (stopped.get()) { src.close(); return }
            src.run()                                              // until the session ends
            reason = sessionEnd ?: "session ended"
        } catch (e: IOException) {
            reason = e.message ?: e.toString()
            Log.w(TAG, "session failed: $reason")
        } finally {
            finish(reason)
        }
    }

    private fun play(sink: InetAddress, rtpPort: Int, c: WfdChoice) {
        choice = c
        val udp = DatagramSocket()
        udp.sendBufferSize = cfg.sendBufferBytes
        udp.trafficClass = 0xB8                                  // DSCP EF: Wi-Fi WMM voice/video queue where honoured
        val dest = InetSocketAddress(sink, rtpPort)
        val pkt = DatagramPacket(ByteArray(0), 0, dest)
        val t0 = nowUs()
        val audio = when (c.audio) {
            WfdAudio.AAC -> TsMuxer.Audio.AAC
            WfdAudio.LPCM -> TsMuxer.Audio.LPCM
            WfdAudio.NONE -> TsMuxer.Audio.NONE
        }
        val rtp = RtpTsPacketizer(SecureRandom().nextInt(), { (nowUs() - t0) * 9 / 100 }) { b, n ->
            pkt.setData(b, 0, n)
            try { udp.send(pkt) } catch (e: IOException) { Log.w(TAG, "RTP send: ${e.message}") }
        }
        val mux = TsMuxer(audio, rtp)
        media = Media(udp, mux, rtp, t0)
        Log.i(TAG, "PLAY: streaming ${c.mode.width}x${c.mode.height}p${c.mode.fps} + ${c.audio} to ${sink.hostAddress}:$rtpPort")
        events.onStatus(Status.PLAYING, "${c.mode.width}x${c.mode.height}p${c.mode.fps}")
        events.onStartMedia(c)
    }

    private fun clock90k(m: Media, us: Long) = (us - m.t0 + 1_000_000L) * 9 / 100

    /** One H.264 access unit, Annex-B, with SPS/PPS in front of key frames. */
    fun sendVideo(au: ByteArray, captureUs: Long, key: Boolean) {
        val m = media
        if (m == null || stopped.get()) { dropped++; return }
        val now = nowUs()
        synchronized(m) {
            m.mux.writeVideo(au, clock90k(m, captureUs + cfg.ptsDelayUs), clock90k(m, now), key, now)
        }
        if (key) keyFrames++
        pacing.frame(now, au.size, key, now - captureUs, choice?.mode?.fps ?: 60)?.let {
            lastWindow = it
            Log.i(TAG, "sent $it")
        }
    }

    /** One audio unit: an ADTS frame (AAC) or 16-bit big-endian stereo PCM (LPCM). */
    fun sendAudio(frame: ByteArray, captureUs: Long) {
        val m = media ?: return
        if (stopped.get()) return
        synchronized(m) { m.mux.writeAudio(frame, clock90k(m, captureUs + cfg.ptsDelayUs), nowUs()) }
    }

    fun stats(): Stats {
        val m = media
        return Stats(m?.mux?.videoFrames ?: 0, m?.mux?.audioFrames ?: 0, m?.rtp?.datagrams ?: 0, m?.rtp?.bytes ?: 0,
            keyFrames, source?.idrRequests ?: 0, dropped, lastWindow)
    }

    /** End the cast: TEARDOWN through the sink, then MICE STOP_PROJECTION. */
    fun stop() {
        if (!stopped.compareAndSet(false, true)) return
        val s = source
        if (s != null && s.state >= WfdSource.State.SETUP && s.state != WfdSource.State.ENDED) s.triggerTeardown() else s?.close()
        try { server?.close() } catch (_: IOException) { }
        if (s == null) finish("stopped")
    }

    @Volatile private var sessionEnd: String? = null
    private val finished = AtomicBoolean()
    private fun finish(reason: String) {
        if (!finished.compareAndSet(false, true)) return
        stopped.set(true)
        media?.let { synchronized(it) { it.udp.close() } }
        mice?.stop()
        try { server?.close() } catch (_: IOException) { }
        events.onStatus(Status.ENDED, reason)
        events.onEnd(reason)
    }

    /** Wait for the session thread (tools). */
    fun join(ms: Long = 0) = thread?.join(ms)

    override fun close() = stop()
}
