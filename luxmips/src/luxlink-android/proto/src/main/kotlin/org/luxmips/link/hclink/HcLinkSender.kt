// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.hclink

import org.luxmips.link.util.Log
import org.luxmips.link.util.nowUs
import java.io.Closeable
import java.io.IOException
import java.io.OutputStream
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.net.SocketTimeoutException
import java.util.concurrent.ArrayBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import javax.net.SocketFactory

/**
 * A sender for stock HiChip receivers (docs/hclink/PROTOCOL.md 3.4):
 *
 *   phone -> receiver TCP 8980 (Main); receiver -> phone 8981 (Video) and 8982 (Audio)
 *   SETR (check 1) at 0, 5, 10, 15 s until SETV; PING every second; SINF, then VID buffers
 *   (codec config first, then one access unit each), AUD PCM s16le 48 kHz stereo.
 *
 * Within what a receiver accepts: the 8981/8982 listeners take only the receiver's address (so no
 * other host on the LAN can take the stream); SPS/PPS go out before every key frame, so a receiver
 * can start mid-stream; the video queue is short (3 frames / 120 ms) and congestion drops to the
 * next key frame and lowers the bitrate at once; audio older than 200 ms is dropped.
 */
class HcLinkSender(private val cfg: Config, private val events: Events) : Closeable {
    data class Config(
        val host: String,
        val mainPort: Int = 8980,
        val videoPort: Int = 8981,
        val audioPort: Int = 8982,
        val connectTimeoutMs: Int = 10_000,
        /** Sockets on a specific network (soft-AP or Wi-Fi Direct on Android); null = default. */
        val socketFactory: SocketFactory? = null,
        val bindAddress: InetAddress? = null,
        val heartbeatTimeoutMs: Long = 10_000,
        val maxQueuedFrames: Int = 3,
        val maxQueueAgeUs: Long = 120_000,
    )

    interface Events {
        fun onStatus(status: String) {}
        /** Handshake done: start capture with these parameters (codec, size, fps, bitrate, audio). */
        fun onDevice(setv: HcSetv)
        fun onVideoReady() {}
        fun onAudioReady() {}
        /** STOP: stop capturing; the session stays up. */
        fun onStopCapture() {}
        fun onPause() {}
        /** RESM: restart the encoder (SINF, SPS/PPS, key frame). */
        fun onResume() {}
        fun onSettings(s: HcSettings) {}
        /** The link is congested: a key frame now, and a lower bitrate. */
        fun onCongestion(newBitrate: Int) {}
        fun onBitrate(bitrate: Int) {}
        fun onEnd(reason: String)
    }

    companion object { private const val TAG = "HcLink" }

    private val seq = AtomicInteger(0)
    private val stopped = AtomicBoolean()
    private var main: Socket? = null
    private var video: Socket? = null
    private var audio: Socket? = null
    private val listeners = ArrayList<ServerSocket>()
    private val mainLock = Any()
    @Volatile var setv: HcSetv? = null; private set
    @Volatile var settings = HcSettings(); private set
    @Volatile var paused = false; private set
    @Volatile private var lastReceiverPing = 0L
    @Volatile private var waitKey = false
    @Volatile var bitrate = 0; private set
    private var lastCongestionMs = 0L
    private var lastRaiseMs = 0L
    private class Out(val data: ByteArray, val tUs: Long, val key: Boolean, val config: Boolean, val type: HcType = HcType.VID)
    private val vq = ArrayBlockingQueue<Out>(64)
    private val aq = ArrayBlockingQueue<Out>(64)
    var videoSent = 0L; private set
    var videoDropped = 0L; private set
    var audioSent = 0L; private set
    private var config: ByteArray? = null

    fun start() = Thread(::run, "hclink-main").apply { isDaemon = true; start() }

    private fun run() {
        var reason = "stopped"
        try {
            val peer = InetAddress.getByName(cfg.host)
            // Listen before connecting: the receiver connects back as soon as it accepts Main.
            val vs = listen(cfg.videoPort)
            val ass = listen(cfg.audioPort)
            acceptFrom(vs, peer, "video") { s -> video = s; events.onVideoReady(); startWriter(s, vq, "hclink-video") }
            acceptFrom(ass, peer, "audio") { s -> audio = s; events.onAudioReady(); startWriter(s, aq, "hclink-audio") }
            val m = (cfg.socketFactory ?: SocketFactory.getDefault()).createSocket()
            m.tcpNoDelay = true
            m.sendBufferSize = 256 * 1024
            m.connect(InetSocketAddress(peer, cfg.mainPort), cfg.connectTimeoutMs)
            main = m
            events.onStatus("connected")
            Log.i(TAG, "Main connected to ${cfg.host}:${cfg.mainPort}")
            Thread(::control, "hclink-control").apply { isDaemon = true; start() }
            val input = m.getInputStream()
            while (!stopped.get()) {
                val p = HcPacket.read(input) ?: throw IOException("the receiver closed the connection")
                handle(p)
            }
        } catch (e: IOException) {
            if (!stopped.get()) reason = e.message ?: e.toString()
        } finally {
            finish(reason)
        }
    }

    private fun listen(port: Int): ServerSocket {
        val s = ServerSocket()
        s.reuseAddress = true
        s.bind(InetSocketAddress(cfg.bindAddress, port))
        listeners.add(s)
        return s
    }

    /** One connection from the receiver's address; others are refused (and logged). */
    private fun acceptFrom(ss: ServerSocket, peer: InetAddress, what: String, onConnected: (Socket) -> Unit) {
        Thread({
            try {
                ss.soTimeout = 30_000
                while (!stopped.get()) {
                    val s = ss.accept()
                    if (s.inetAddress != peer) {
                        Log.w(TAG, "$what connection from ${s.inetAddress.hostAddress} refused (not the receiver)")
                        s.close()
                        continue
                    }
                    s.tcpNoDelay = true
                    s.sendBufferSize = 256 * 1024
                    Log.i(TAG, "$what channel connected")
                    onConnected(s)
                    break
                }
            } catch (e: SocketTimeoutException) {
                Log.w(TAG, "the receiver never opened the $what channel")
            } catch (e: IOException) { }
            try { ss.close() } catch (_: IOException) { }
        }, "hclink-accept-$what").apply { isDaemon = true; start() }
    }

    /** SETR until SETV (0, 5, 10, 15 s; give up at 20 s), PING every second, the heartbeat check. */
    private fun control() {
        val t0 = System.currentTimeMillis()
        var setrSent = 0
        try {
            while (!stopped.get()) {
                val t = System.currentTimeMillis() - t0
                if (setv == null) {
                    if (setrSent < 4 && t >= setrSent * 5000L) {
                        sendMain(HcType.SETR, ByteArray(4))
                        setrSent++
                    } else if (t >= 20_000) {
                        return finish("no answer to the handshake (SETV)")
                    }
                }
                sendMain(HcType.PING, ByteArray(0))
                val lp = lastReceiverPing
                if (lp != 0L && System.currentTimeMillis() - lp > cfg.heartbeatTimeoutMs) return finish("the receiver stopped answering")
                raiseBitrate()
                Thread.sleep(1000 - (System.currentTimeMillis() - t0) % 1000)
            }
        } catch (_: InterruptedException) {
        } catch (e: IOException) {
            finish("send failed: ${e.message}")
        }
    }

    private fun handle(p: HcPacket) {
        when (p.type) {
            HcType.SETV -> {
                val v = HcSetv.parse(p.payload)
                val first = setv == null
                setv = v
                bitrate = v.bitrateOrDefault
                settings = HcSettings(v.outResolution, v.verticalMode, v.verticalAutoRevolve, v.fullMode)
                Log.i(TAG, "SETV: ${v.product} v${v.version}, ${v.shortLong}, codec ${v.codec}, ${v.fpsOrDefault} fps, " +
                    "${v.bitrateOrDefault / 1000} kbit/s, audio ${v.audio}")
                if (first) { events.onStatus("ready"); events.onDevice(v) }
            }
            HcType.PING -> lastReceiverPing = System.currentTimeMillis()
            HcType.STOP -> events.onStopCapture()
            HcType.PAUS -> { paused = true; events.onPause() }
            HcType.RESM -> { paused = false; waitKey = true; events.onResume() }
            HcType.SETS, HcType.SETC, HcType.SETF -> {
                val s = when (p.type) {
                    HcType.SETS -> HcSettings.parse(p.payload) ?: return
                    HcType.SETC -> settings.copy(verticalMode = p.int(0))
                    else -> settings.copy(verticalAutoRevolve = p.int(0), fullMode = p.int(4))
                }
                settings = s
                events.onSettings(s)
                sendMain(HcType.SETS, s.encode())                // the stock phone echoes the full set
            }
            else -> Log.d(TAG, "ignored ${p.type} (${p.payload.size} bytes)")
        }
    }

    private fun write(o: OutputStream, type: HcType, payload: ByteArray, off: Int = 0, len: Int = payload.size - off) {
        o.write(HcPacket.encode(type, payload, seq.getAndIncrement(), off, len))   // one write per packet
        o.flush()
    }

    fun sendMain(type: HcType, payload: ByteArray) {
        val m = main ?: return
        synchronized(mainLock) { write(m.getOutputStream(), type, payload) }
    }

    /** Before every encoder (re)start, on the Video channel. */
    fun sendSinf(landscape: Boolean, encW: Int, encH: Int, screenW: Int, screenH: Int) {
        vq.clear()
        enqueue(vq, Out(hcSinf(landscape, encW, encH, screenW, screenH), nowUs(), key = true, config = true, type = HcType.SINF))
    }

    /** One encoder output buffer (codec config, or one access unit). Annex-B. */
    fun sendVideo(buf: ByteArray, key: Boolean, codecConfig: Boolean) {
        if (paused || stopped.get()) return
        if (codecConfig) { config = buf; enqueue(vq, Out(buf, nowUs(), key = false, config = true)); return }
        if (waitKey && !key) { videoDropped++; return }
        if (key) {
            waitKey = false
            // A receiver that starts or recovers mid-stream needs the parameter sets again.
            config?.let { if (!org.luxmips.link.ts.H264.hasSps(buf)) enqueue(vq, Out(it, nowUs(), key = false, config = true)) }
        }
        val now = nowUs()
        val head = vq.peek()
        val frames = vq.count { !it.config }
        if (frames >= cfg.maxQueuedFrames || (head != null && now - head.tUs > cfg.maxQueueAgeUs)) congested()
        if (waitKey && !key) { videoDropped++; return }
        enqueue(vq, Out(buf, now, key, false))
    }

    /** PCM s16le stereo 48 kHz (only when SETV asked for audio). */
    fun sendAudio(pcm: ByteArray, len: Int = pcm.size) {
        if (paused || stopped.get() || setv?.audio != true) return
        val now = nowUs()
        while (true) { val h = aq.peek() ?: break; if (now - h.tUs > 200_000) aq.poll() else break }
        enqueue(aq, Out(pcm.copyOf(len), now, false, false, HcType.AUD))
    }

    fun sendLock(locked: Boolean) = sendMain(HcType.LOCK, ByteArray(4).also { it[3] = if (locked) 1 else 0 })
    /** Android stopped the capture. */
    fun sendCaptureEnded() = sendMain(HcType.INTE, ByteArray(0))
    fun sendSettings(s: HcSettings) { settings = s; sendMain(HcType.SETS, s.encode()) }

    private fun enqueue(q: ArrayBlockingQueue<Out>, o: Out) {
        if (!q.offer(o)) { q.poll(); q.offer(o); if (q === vq) { videoDropped++; congested() } }
    }

    private fun congested() {
        val now = System.currentTimeMillis()
        // Keep parameter sets and SINF, drop the frames.
        val keep = vq.filter { it.config }
        val dropped = vq.size - keep.size
        vq.clear(); keep.forEach { vq.offer(it) }
        videoDropped += dropped
        waitKey = true
        if (now - lastCongestionMs > 1000) {
            lastCongestionMs = now
            val max = setv?.bitrateOrDefault ?: 16_000_000
            bitrate = maxOf(1_000_000, (bitrate.takeIf { it > 0 } ?: max) * 3 / 4)
            Log.i(TAG, "congestion: dropped $dropped frames, bitrate ${bitrate / 1000} kbit/s, waiting for a key frame")
            events.onCongestion(bitrate)
        }
    }

    private fun raiseBitrate() {
        val v = setv ?: return
        if (!v.rateControl) return
        val now = System.currentTimeMillis()
        if (now - lastCongestionMs < 5000 || now - lastRaiseMs < 2000) return
        val max = v.bitrateOrDefault
        if (bitrate in 1 until max) {
            lastRaiseMs = now
            bitrate = minOf(max, bitrate + maxOf(250_000, bitrate / 10))
            events.onBitrate(bitrate)
        }
    }

    private fun startWriter(s: Socket, q: ArrayBlockingQueue<Out>, name: String) {
        Thread({
            try {
                val o = s.getOutputStream()
                while (!stopped.get()) {
                    val x = q.poll(500, TimeUnit.MILLISECONDS) ?: continue
                    val t = x.type
                    if (x.data.isEmpty()) continue                // never an empty payload
                    write(o, t, x.data)
                    if (t == HcType.VID && !x.config) videoSent++
                    if (t == HcType.AUD) audioSent++
                }
            } catch (_: InterruptedException) {
            } catch (e: IOException) {
                Log.w(TAG, "$name channel: ${e.message}")      // closing Video/Audio does not end the session
            }
        }, name).apply { isDaemon = true; start() }
    }

    private val finished = AtomicBoolean()
    private fun finish(reason: String) {
        if (!finished.compareAndSet(false, true)) return
        stopped.set(true)
        for (s in listOf(main, video, audio)) try { s?.close() } catch (_: IOException) { }
        for (l in listeners) try { l.close() } catch (_: IOException) { }
        Log.i(TAG, "session ended: $reason")
        events.onStatus("ended")
        events.onEnd(reason)
    }

    /** End the session: close Main (the stock way; there is no goodbye message). */
    override fun close() = finish("stopped")
}
