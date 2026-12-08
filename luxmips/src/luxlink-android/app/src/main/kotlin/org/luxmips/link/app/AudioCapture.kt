// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.annotation.SuppressLint
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioPlaybackCaptureConfiguration
import android.media.AudioRecord
import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaFormat
import android.media.projection.MediaProjection
import android.os.Build
import android.annotation.TargetApi
import org.luxmips.link.ts.Adts
import org.luxmips.link.util.Log
import org.luxmips.link.util.nowUs
import java.util.concurrent.atomic.AtomicBoolean

/**
 * The phone's playback sound (Android 10+, AudioPlaybackCapture: media, games, unknown usages;
 * apps that forbid capture stay silent), 48 kHz stereo 16-bit, read in 10 ms pieces.
 *
 * Output per [Mode]: PCM_LE (HiChip AUD), PCM_BE (Wi-Fi Display LPCM: big-endian), or AAC-LC
 * 128 kbit/s in ADTS frames (Wi-Fi Display AAC). Timestamps are the capture time on the [nowUs]
 * clock, the same as the video's.
 */
@TargetApi(29)
class AudioCapture(
    private val projection: MediaProjection,
    private val mode: Mode,
    private val chunkMs: Int = 10,
    private val out: (ByteArray, Int, Long) -> Unit,
) {
    enum class Mode { PCM_LE, PCM_BE, AAC }

    companion object {
        private const val TAG = "Audio"
        const val RATE = 48000
    }

    private val stop = AtomicBoolean()
    private var thread: Thread? = null
    @Volatile var nonSilent = false; private set

    fun start() {
        thread = Thread(::run, "audio-capture").apply { priority = Thread.MAX_PRIORITY; start() }
    }

    fun stop() {
        stop.set(true)
        thread?.join(1000)
    }

    @SuppressLint("MissingPermission")
    private fun run() {
        android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_AUDIO)
        var rec: AudioRecord? = null
        var aac: MediaCodec? = null
        try {
            val cfg = AudioPlaybackCaptureConfiguration.Builder(projection)
                .addMatchingUsage(AudioAttributes.USAGE_MEDIA)
                .addMatchingUsage(AudioAttributes.USAGE_GAME)
                .addMatchingUsage(AudioAttributes.USAGE_UNKNOWN)
                .build()
            val fmt = AudioFormat.Builder().setSampleRate(RATE).setChannelMask(AudioFormat.CHANNEL_IN_STEREO)
                .setEncoding(AudioFormat.ENCODING_PCM_16BIT).build()
            val min = AudioRecord.getMinBufferSize(RATE, AudioFormat.CHANNEL_IN_STEREO, AudioFormat.ENCODING_PCM_16BIT)
            rec = AudioRecord.Builder().setAudioFormat(fmt).setBufferSizeInBytes(maxOf(min * 2, 16 * 1024))
                .setAudioPlaybackCaptureConfig(cfg).build()
            if (mode == Mode.AAC) aac = aacEncoder()
            rec.startRecording()
            val chunk = RATE * chunkMs / 1000 * 4
            val buf = ByteArray(chunk)
            var samples = 0L
            var t0 = 0L
            val info = MediaCodec.BufferInfo()
            var aacPts = 0L
            while (!stop.get()) {
                var got = 0
                while (got < chunk && !stop.get()) {
                    val n = rec.read(buf, got, chunk - got)
                    if (n <= 0) { Thread.sleep(2); if (n < 0) throw IllegalStateException("AudioRecord.read $n") else continue }
                    got += n
                }
                if (got < chunk) break
                val now = nowUs()
                if (samples == 0L) t0 = now - chunkMs * 1000L
                // Capture time of this chunk's first sample, on a clock that does not drift from the samples.
                val pts = t0 + samples * 1_000_000 / RATE
                samples += chunk / 4
                if (!nonSilent) for (i in 0 until chunk step 64) if (Math.abs((buf[i].toInt() and 255) or (buf[i + 1].toInt() shl 8)) > 64) { nonSilent = true; break }
                when (mode) {
                    Mode.PCM_LE -> out(buf, chunk, pts)
                    Mode.PCM_BE -> {
                        val be = ByteArray(chunk)
                        for (i in 0 until chunk step 2) { be[i] = buf[i + 1]; be[i + 1] = buf[i] }
                        out(be, chunk, pts)
                    }
                    Mode.AAC -> {
                        val c = aac!!
                        val ii = c.dequeueInputBuffer(5000)
                        if (ii >= 0) {
                            val ib = c.getInputBuffer(ii)!!
                            ib.clear(); ib.put(buf, 0, chunk)
                            c.queueInputBuffer(ii, 0, chunk, pts, 0)
                        }
                        while (true) {
                            val oi = c.dequeueOutputBuffer(info, 0)
                            if (oi < 0) break
                            if (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG == 0 && info.size > 0) {
                                val ob = c.getOutputBuffer(oi)!!
                                ob.position(info.offset).limit(info.offset + info.size)
                                val raw = ByteArray(info.size).also { ob.get(it) }
                                val frame = Adts.frame(raw, RATE, 2)
                                aacPts = info.presentationTimeUs
                                out(frame, frame.size, aacPts)
                            }
                            c.releaseOutputBuffer(oi, false)
                        }
                    }
                }
            }
        } catch (e: Exception) {
            if (!stop.get()) Log.w(TAG, "playback capture stopped: $e")
        } finally {
            try { rec?.stop() } catch (_: Exception) { }
            rec?.release()
            try { aac?.stop() } catch (_: Exception) { }
            aac?.release()
        }
    }

    private fun aacEncoder(): MediaCodec {
        val f = MediaFormat.createAudioFormat(MediaFormat.MIMETYPE_AUDIO_AAC, RATE, 2)
        f.setInteger(MediaFormat.KEY_AAC_PROFILE, MediaCodecInfo.CodecProfileLevel.AACObjectLC)
        f.setInteger(MediaFormat.KEY_BIT_RATE, 128_000)
        f.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 16 * 1024)
        if (Build.VERSION.SDK_INT >= 30) f.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
        val c = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_AUDIO_AAC)
        c.configure(f, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
        c.start()
        return c
    }
}
