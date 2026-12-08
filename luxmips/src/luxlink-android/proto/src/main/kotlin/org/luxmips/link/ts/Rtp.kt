// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.ts

import org.luxmips.link.util.putBe16
import org.luxmips.link.util.putBe32

/**
 * RTP for MPEG-TS (RFC 2250, payload type 33): up to seven 188-byte packets a datagram (1328 bytes,
 * below any Wi-Fi MTU). [flush] sends a partial datagram at the end of each PES, so no frame waits.
 */
class RtpTsPacketizer(
    private val ssrc: Int,
    private val clock90k: () -> Long,
    private val send: (ByteArray, Int) -> Unit,
) : TsMuxer.Sink {
    private val buf = ByteArray(12 + 7 * 188)
    private var n = 0
    var seq = (Math.random() * 65536).toInt() and 0xffff
        private set
    var datagrams = 0L; private set
    var bytes = 0L; private set

    override fun packet(pkt: ByteArray) {
        System.arraycopy(pkt, 0, buf, 12 + n * 188, 188)
        if (++n == 7) flush()
    }

    override fun endOfUnit() = flush()

    fun flush() {
        if (n == 0) return
        buf[0] = 0x80.toByte()
        buf[1] = 33
        buf.putBe16(2, seq)
        buf.putBe32(4, clock90k().toInt())
        buf.putBe32(8, ssrc)
        val len = 12 + n * 188
        send(buf, len)
        seq = (seq + 1) and 0xffff
        datagrams++
        bytes += len
        n = 0
    }
}

/** ADTS headers for raw AAC frames from a hardware encoder (MediaCodec gives no ADTS). */
object Adts {
    private val RATES = intArrayOf(96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350)

    fun rateIndex(rate: Int): Int = RATES.indexOf(rate).also { require(it >= 0) { "unsupported AAC rate $rate" } }

    /** 7-byte header (no CRC) + [raw]. [objectType] 2 = AAC-LC. */
    fun frame(raw: ByteArray, rate: Int, channels: Int, objectType: Int = 2, off: Int = 0, len: Int = raw.size - off): ByteArray {
        val total = 7 + len
        val r = rateIndex(rate)
        val out = ByteArray(total)
        out[0] = 0xFF.toByte()
        out[1] = 0xF1.toByte()                             // MPEG-4, layer 0, no CRC
        out[2] = (((objectType - 1) shl 6) or (r shl 2) or (channels ushr 2)).toByte()
        out[3] = (((channels and 3) shl 6) or (total ushr 11)).toByte()
        out[4] = (total ushr 3).toByte()
        out[5] = (((total and 7) shl 5) or 0x1F).toByte()  // buffer fullness 0x7FF (VBR)
        out[6] = 0xFC.toByte()                             // one raw data block
        System.arraycopy(raw, off, out, 7, len)
        return out
    }

    /** ADTS frames of a file (laptop tools): each element is one complete frame with its header. */
    fun split(stream: ByteArray): List<ByteArray> {
        val out = ArrayList<ByteArray>()
        var i = 0
        while (i + 7 <= stream.size) {
            if ((stream[i].toInt() and 0xff) != 0xFF || (stream[i + 1].toInt() and 0xF0) != 0xF0) { i++; continue }
            val len = ((stream[i + 3].toInt() and 3) shl 11) or ((stream[i + 4].toInt() and 0xff) shl 3) or
                ((stream[i + 5].toInt() and 0xff) ushr 5)
            if (len < 7 || i + len > stream.size) break
            out.add(stream.copyOfRange(i, i + len))
            i += len
        }
        return out
    }
}
