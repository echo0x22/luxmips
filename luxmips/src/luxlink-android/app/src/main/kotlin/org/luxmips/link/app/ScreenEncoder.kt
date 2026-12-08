// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.media.projection.MediaProjection
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.HandlerThread
import android.view.Surface
import org.luxmips.link.ts.H264
import org.luxmips.link.util.Log
import org.luxmips.link.util.PacingStats
import org.luxmips.link.util.nowUs
import java.io.ByteArrayOutputStream

/**
 * Screen -> H.264 for real-time casting: MediaProjection mirrors the display into a VirtualDisplay
 * whose surface is the encoder's input.
 *
 * Tuned for latency and a steady 60 fps:
 * - KEY_PRIORITY 0 (real time) and KEY_OPERATING_RATE = fps, KEY_LOW_LATENCY (API 30, and the
 *   Qualcomm vendor key), KEY_LATENCY 1, no B frames, CBR where the encoder has it;
 * - KEY_REPEAT_PREVIOUS_FRAME_AFTER 1.5 frame periods, so a still screen keeps a steady cadence
 *   (the virtual display only produces frames when something changes), and KEY_MAX_FPS_TO_ENCODER
 *   so a 90/120 Hz phone still sends 60;
 * - SPS/PPS in front of every key frame (KEY_PREPEND_HEADER_TO_SYNC_FRAMES where available, and
 *   by hand otherwise), key frames on request (the sink's wfd_idr_request), live bitrate changes.
 *
 * On Android 14+ a projection allows one VirtualDisplay: a restart (new size, new encoder) keeps the
 * display and gives it the new encoder's surface.
 */
class ScreenEncoder(
    private val projection: MediaProjection,
    private val densityDpi: Int,
    private val sink: Sink,
) {
    interface Sink {
        /** SPS+PPS (Annex-B), once per encoder start (before the first frame). */
        fun onConfig(csd: ByteArray) {}
        /** One access unit (Annex-B); key frames carry SPS/PPS. [ptsUs]: capture time ([nowUs] clock). */
        fun onFrame(au: ByteArray, ptsUs: Long, key: Boolean)
        fun onError(e: Exception) {}
    }

    data class Plan(
        val width: Int, val height: Int, val fps: Int, val bitrate: Int,
        val keyIntervalS: Float = 2f, val high: Boolean = true, val cbr: Boolean = true,
    )

    companion object {
        private const val TAG = "Encoder"
        const val PROFILE_CONSTRAINED_BASELINE = 0x10000
        const val PROFILE_CONSTRAINED_HIGH = 0x80000

        fun pickEncoder(w: Int, h: Int): MediaCodecInfo? {
            val all = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.filter { ci ->
                ci.isEncoder && ci.supportedTypes.any { it.equals("video/avc", true) } &&
                    try { ci.getCapabilitiesForType("video/avc").videoCapabilities?.isSizeSupported(w, h) == true } catch (e: Exception) { false }
            }
            fun hw(ci: MediaCodecInfo) = if (Build.VERSION.SDK_INT >= 29) ci.isHardwareAccelerated else
                !ci.name.startsWith("OMX.google.") && !ci.name.startsWith("c2.android.")
            return all.firstOrNull { hw(it) } ?: all.firstOrNull()
        }
    }

    private var codec: MediaCodec? = null
    private var display: VirtualDisplay? = null
    private var surface: Surface? = null
    private var thread: HandlerThread? = null
    @Volatile private var running = false
    @Volatile var plan: Plan? = null; private set
    private var config: ByteArray? = null
    private var tsOffset: Long? = null
    val pacing = PacingStats()
    @Volatile var lastWindow: PacingStats.Window? = null; private set
    @Volatile var codecName = ""; private set
    var onWindow: ((PacingStats.Window) -> Unit)? = null

    private fun format(p: Plan, info: MediaCodecInfo?, level: Int): MediaFormat {
        val f = MediaFormat.createVideoFormat("video/avc", p.width, p.height)
        f.setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
        f.setInteger(MediaFormat.KEY_BIT_RATE, p.bitrate)
        f.setInteger(MediaFormat.KEY_FRAME_RATE, p.fps)
        f.setFloat(MediaFormat.KEY_I_FRAME_INTERVAL, p.keyIntervalS)
        // 1.5 frame periods: after exactly one, some encoders (Exynos) add a repeat just before
        // the real frame arrives and send up to 80 fps, which MAX_FPS_TO_ENCODER does not stop.
        f.setLong(MediaFormat.KEY_REPEAT_PREVIOUS_FRAME_AFTER, 1_500_000L / p.fps)
        f.setInteger(MediaFormat.KEY_PRIORITY, 0)
        f.setInteger(MediaFormat.KEY_OPERATING_RATE, p.fps)
        if (level >= 1) {
            f.setInteger(MediaFormat.KEY_LATENCY, 1)
            if (Build.VERSION.SDK_INT >= 30) f.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
            f.setInteger("vendor.qti-ext-enc-low-latency.enable", 1)
        }
        if (Build.VERSION.SDK_INT >= 29) {
            f.setFloat(MediaFormat.KEY_MAX_FPS_TO_ENCODER, p.fps.toFloat())
            f.setInteger(MediaFormat.KEY_PREPEND_HEADER_TO_SYNC_FRAMES, 1)
            f.setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0)
        }
        val caps = info?.getCapabilitiesForType("video/avc")
        if (level >= 2 && p.cbr && caps?.encoderCapabilities?.isBitrateModeSupported(MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR) == true)
            f.setInteger(MediaFormat.KEY_BITRATE_MODE, MediaCodecInfo.EncoderCapabilities.BITRATE_MODE_CBR)
        if (level >= 2 && caps != null) {
            val profiles = caps.profileLevels.map { it.profile }.toSet()
            val want = if (p.high) listOf(PROFILE_CONSTRAINED_HIGH, MediaCodecInfo.CodecProfileLevel.AVCProfileHigh,
                PROFILE_CONSTRAINED_BASELINE, MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline)
                else listOf(PROFILE_CONSTRAINED_BASELINE, MediaCodecInfo.CodecProfileLevel.AVCProfileBaseline)
            want.firstOrNull { it in profiles }?.let {
                f.setInteger(MediaFormat.KEY_PROFILE, it)
                f.setInteger(MediaFormat.KEY_LEVEL, if (p.width * p.height * p.fps > 1280 * 720 * 30) MediaCodecInfo.CodecProfileLevel.AVCLevel32
                    else MediaCodecInfo.CodecProfileLevel.AVCLevel31)
            }
        }
        return f
    }

    /** Start (or restart with a new plan). The VirtualDisplay is created once and then reused. */
    @Synchronized fun start(p: Plan) {
        stopCodec()
        plan = p
        val info = pickEncoder(p.width, p.height)
        var c: MediaCodec? = null
        var lastErr: Exception? = null
        // Most to least ambitious: some encoders refuse a key they do not know at configure().
        for (level in 2 downTo 0) {
            try {
                c = if (info != null) MediaCodec.createByCodecName(info.name) else MediaCodec.createEncoderByType("video/avc")
                c.configure(format(p, info, level), null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
                Log.i(TAG, "encoder ${c.name} configured at level $level: ${p.width}x${p.height}@${p.fps} ${p.bitrate / 1000} kbit/s")
                break
            } catch (e: Exception) {
                lastErr = e
                Log.w(TAG, "configure (level $level): $e")
                try { c?.release() } catch (_: Exception) { }
                c = null
            }
        }
        val codec = c ?: throw IllegalStateException("no H.264 encoder: $lastErr")
        codecName = codec.name
        val s = codec.createInputSurface()
        codec.start()
        this.codec = codec
        surface = s
        config = null
        tsOffset = null
        val d = display
        if (d == null) {
            display = projection.createVirtualDisplay("LuxLink", p.width, p.height, densityDpi,
                DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR, s, null, null)
                ?: throw IllegalStateException("Android did not create the shared display")
        } else {
            d.resize(p.width, p.height, densityDpi)
            d.surface = s
        }
        running = true
        val t = HandlerThread("encoder-drain", android.os.Process.THREAD_PRIORITY_URGENT_DISPLAY).apply { start() }
        thread = t
        Handler(t.looper).post { drain(codec) }
    }

    fun requestKeyFrame() {
        val c = codec ?: return
        try { c.setParameters(Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0) }) } catch (e: Exception) { Log.w(TAG, "key frame: $e") }
    }

    fun setBitrate(bps: Int) {
        val c = codec ?: return
        try {
            c.setParameters(Bundle().apply { putInt(MediaCodec.PARAMETER_KEY_VIDEO_BITRATE, bps) })
            plan = plan?.copy(bitrate = bps)
            Log.i(TAG, "bitrate ${bps / 1000} kbit/s")
        } catch (e: Exception) { Log.w(TAG, "bitrate: $e") }
    }

    private fun drain(c: MediaCodec) {
        val info = MediaCodec.BufferInfo()
        val fps = plan?.fps ?: 60
        while (running && codec === c) {
            val idx = try { c.dequeueOutputBuffer(info, 10_000) } catch (e: IllegalStateException) { break }
            when {
                idx == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                    val f = c.outputFormat
                    val csd = ByteArrayOutputStream()
                    for (k in listOf("csd-0", "csd-1")) f.getByteBuffer(k)?.let { b ->
                        val a = ByteArray(b.remaining()); b.duplicate().get(a); csd.write(H264.toAnnexB(a))
                    }
                    if (csd.size() > 0) { config = csd.toByteArray(); sink.onConfig(config!!) }
                }
                idx >= 0 -> {
                    try {
                        val b = c.getOutputBuffer(idx)
                        if (b != null && info.size > 0) {
                            b.position(info.offset).limit(info.offset + info.size)
                            val data = ByteArray(info.size).also { b.get(it) }
                            if (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG != 0) {
                                val csd = H264.toAnnexB(data)
                                if (config == null) { config = csd; sink.onConfig(csd) }
                            } else {
                                val key = info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME != 0
                                var au = H264.toAnnexB(data)
                                if (key) au = H264.withConfig(au, config)
                                val now = nowUs()
                                // Surface timestamps are CLOCK_MONOTONIC like nowUs(); guard against a device that differs.
                                val off = tsOffset ?: (if (Math.abs(now - info.presentationTimeUs) < 5_000_000) 0L else now - info.presentationTimeUs).also { tsOffset = it }
                                val pts = info.presentationTimeUs + off
                                sink.onFrame(au, pts, key)
                                pacing.frame(now, au.size, key, now - pts, fps)?.let { w ->
                                    lastWindow = w
                                    Log.i(TAG, "encoded $w")
                                    onWindow?.invoke(w)
                                }
                            }
                        }
                    } catch (e: Exception) {
                        Log.e(TAG, "frame", e)
                        sink.onError(e)
                    } finally {
                        try { c.releaseOutputBuffer(idx, false) } catch (_: IllegalStateException) { }
                    }
                    if (info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM != 0) break
                }
            }
        }
    }

    @Synchronized private fun stopCodec() {
        running = false
        val c = codec
        codec = null
        thread?.quitSafely()
        thread?.join(500)
        thread = null
        if (c != null) {
            try { c.stop() } catch (_: Exception) { }
            c.release()
        }
        // Keep the display, detached, until the next start (or release()).
        display?.surface = null
        surface?.release()
        surface = null
    }

    @Synchronized fun release() {
        stopCodec()
        display?.release()
        display = null
    }
}
