// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.ts

import org.luxmips.link.util.putBe16

/**
 * MPEG-TS muxer for Wi-Fi Display: one program, H.264 on PID 0x1011 (also the PCR PID), audio on
 * PID 0x1100 as AAC in ADTS (stream type 0x0F) or WFD LPCM (stream type 0x83, private stream 1).
 *
 * Made for latency, not for broadcast:
 * - every call writes one complete PES and ends with [Sink.endOfUnit], so the RTP packetiser
 *   sends the tail of a frame at once (GStreamer's mpegtsmux holds it until more data arrives,
 *   which cost luxmiracast ~24 ms a frame);
 * - a video PES carries its length whenever it fits in 16 bits, so the sink knows the frame is
 *   complete with its last byte; a longer (unbounded) PES always ends in a packet whose adaptation
 *   field holds at least 3 bytes of stuffing, the end-of-frame mark luxmiracast looks for;
 * - PAT and PMT go out before every key frame and at least every 100 ms.
 */
class TsMuxer(private val audio: Audio, private val sink: Sink) {
    enum class Audio(val streamType: Int, val streamId: Int) {
        NONE(0, 0), AAC(0x0F, 0xC0), LPCM(0x83, 0xBD)
    }

    interface Sink {
        /** One 188-byte TS packet; [pkt] is reused after the call returns. */
        fun packet(pkt: ByteArray)
        /** A PES is complete: flush what is buffered. */
        fun endOfUnit()
    }

    companion object {
        const val PMT_PID = 0x0100
        const val VIDEO_PID = 0x1011
        const val AUDIO_PID = 0x1100
        private const val TABLE_INTERVAL_US = 100_000L

        /** MPEG-2 CRC-32 (poly 0x04C11DB7, no reflection), used by PSI sections. */
        fun crc32(b: ByteArray, off: Int, len: Int): Int {
            var crc = -1
            for (i in off until off + len) {
                crc = crc xor ((b[i].toInt() and 0xff) shl 24)
                repeat(8) { crc = if (crc < 0) (crc shl 1) xor 0x04C11DB7 else crc shl 1 }
            }
            return crc
        }
    }

    private val pkt = ByteArray(188)
    private val cc = IntArray(0x2000)
    private var lastTablesUs = Long.MIN_VALUE
    var videoFrames = 0L; private set
    var audioFrames = 0L; private set
    var packets = 0L; private set
    /** Unbounded PES frames whose access unit delimiter was left out to keep the end mark. */
    var audDropped = 0L; private set

    /** Write PAT and PMT now. */
    fun writeTables() {
        psi(0, pat())
        psi(PMT_PID, pmt())
    }

    /**
     * One H.264 access unit (Annex-B; an AUD of its own is replaced). [pts90k] and [pcr90k] are in
     * 90 kHz units; [nowUs] decides when the tables are due.
     */
    fun writeVideo(au: ByteArray, pts90k: Long, pcr90k: Long, key: Boolean, nowUs: Long) {
        if (key || nowUs - lastTablesUs >= TABLE_INTERVAL_US || lastTablesUs == Long.MIN_VALUE) {
            writeTables()
            lastTablesUs = nowUs
        }
        val body = H264.stripAud(au)
        // With the delimiter, unless an unbounded PES would then end in a nearly full packet.
        var data = H264.AUD + body
        if (14 + data.size > 0xFFFF && !unboundedEndsWell(14 + data.size)) {
            data = body
            audDropped++
        }
        pes(VIDEO_PID, 0xE0, data, pts90k, pcr90k, key, bounded = 14 + data.size <= 0xFFFF)
        videoFrames++
        sink.endOfUnit()
    }

    /**
     * One audio unit: for AAC a complete ADTS frame, for LPCM 16-bit big-endian stereo at 48 kHz
     * (the 4-byte WFD LPCM header is added here).
     */
    fun writeAudio(frame: ByteArray, pts90k: Long, nowUs: Long) {
        if (audio == Audio.NONE) return
        if (lastTablesUs == Long.MIN_VALUE) {
            writeTables()
            lastTablesUs = nowUs
        }
        val data = if (audio == Audio.LPCM) LPCM_HEADER + frame else frame
        pes(AUDIO_PID, audio.streamId, data, pts90k, -1, false, bounded = true)
        audioFrames++
        sink.endOfUnit()
    }

    private val LPCM_HEADER = byteArrayOf(0xA0.toByte(), 0x06, 0x00, 0x11)   // 16 bit, 48 kHz, 2 channels

    /** Does an unbounded video PES of [total] bytes (with its PCR in the first packet) end well? */
    private fun unboundedEndsWell(total: Int): Boolean {
        val first = 184 - 8
        if (total <= first) return first - total >= 1          // PCR packet: any stuffing is seen
        val last = (total - first) % 184                       // 0: the last packet is full
        return last != 0 && 184 - last >= 3                    // flags byte + at least 2 of stuffing
    }

    private fun pat(): ByteArray {
        val s = ByteArray(16)
        s[0] = 0x00; s.putBe16(1, 0xB000 or 13)
        s.putBe16(3, 1); s[5] = 0xC1.toByte(); s[6] = 0; s[7] = 0
        s.putBe16(8, 1); s.putBe16(10, 0xE000 or PMT_PID)
        val crc = crc32(s, 0, 12)
        s[12] = (crc ushr 24).toByte(); s[13] = (crc ushr 16).toByte(); s[14] = (crc ushr 8).toByte(); s[15] = crc.toByte()
        return s.copyOf(16)
    }

    private fun pmt(): ByteArray {
        val streams = if (audio == Audio.NONE) 1 else 2
        val len = 9 + 5 * streams + 4
        val s = ByteArray(3 + len)
        s[0] = 0x02; s.putBe16(1, 0xB000 or len)
        s.putBe16(3, 1); s[5] = 0xC1.toByte(); s[6] = 0; s[7] = 0
        s.putBe16(8, 0xE000 or VIDEO_PID)
        s.putBe16(10, 0xF000)
        var o = 12
        s[o] = 0x1B; s.putBe16(o + 1, 0xE000 or VIDEO_PID); s.putBe16(o + 3, 0xF000); o += 5
        if (audio != Audio.NONE) {
            s[o] = audio.streamType.toByte(); s.putBe16(o + 1, 0xE000 or AUDIO_PID); s.putBe16(o + 3, 0xF000); o += 5
        }
        val crc = crc32(s, 0, o)
        s[o] = (crc ushr 24).toByte(); s[o + 1] = (crc ushr 16).toByte(); s[o + 2] = (crc ushr 8).toByte(); s[o + 3] = crc.toByte()
        return s
    }

    private fun psi(pid: Int, section: ByteArray) {
        java.util.Arrays.fill(pkt, 0xFF.toByte())
        header(pid, pusi = true, afc = 1)
        pkt[4] = 0
        System.arraycopy(section, 0, pkt, 5, section.size)
        emit()
    }

    private fun header(pid: Int, pusi: Boolean, afc: Int) {
        pkt[0] = 0x47
        pkt[1] = ((if (pusi) 0x40 else 0) or (pid ushr 8)).toByte()
        pkt[2] = pid.toByte()
        pkt[3] = ((afc shl 4) or cc[pid]).toByte()
        cc[pid] = (cc[pid] + 1) and 15
    }

    private fun emit() {
        packets++
        sink.packet(pkt)
    }

    private fun putPts(b: ByteArray, o: Int, marker: Int, pts: Long) {
        b[o] = ((marker shl 4) or ((pts ushr 29).toInt() and 0x0E) or 1).toByte()
        b[o + 1] = (pts ushr 22).toByte()
        b[o + 2] = (((pts ushr 14).toInt() and 0xFE) or 1).toByte()
        b[o + 3] = (pts ushr 7).toByte()
        b[o + 4] = (((pts shl 1).toInt() and 0xFE) or 1).toByte()
    }

    private fun pes(pid: Int, streamId: Int, data: ByteArray, pts90k: Long, pcr90k: Long, key: Boolean, bounded: Boolean) {
        val h = ByteArray(14)
        h[0] = 0; h[1] = 0; h[2] = 1; h[3] = streamId.toByte()
        val plen = 8 + data.size
        h.putBe16(4, if (bounded && plen <= 0xFFFF) plen else 0)
        h[6] = 0x84.toByte()                    // marker '10', data_alignment_indicator
        h[7] = 0x80.toByte()                    // PTS only (no B frames: DTS = PTS)
        h[8] = 5
        putPts(h, 9, 2, pts90k and 0x1FFFFFFFFL)
        val total = h.size + data.size
        var sent = 0                            // bytes of (h + data) written so far
        var first = true
        while (sent < total) {
            val pcr = first && pcr90k >= 0
            val afFields = if (pcr) 7 else 0    // flags + PCR
            val room = 184 - (if (pcr) 1 + afFields else 0)
            val n = minOf(room, total - sent)
            val stuff = room - n
            val hasAf = pcr || stuff > 0
            java.util.Arrays.fill(pkt, 0xFF.toByte())
            header(pid, pusi = first, afc = if (hasAf) 3 else 1)
            var o = 4
            if (hasAf) {
                if (pcr) {
                    pkt[4] = (afFields + stuff).toByte()
                    pkt[5] = ((if (key) 0x40 else 0) or 0x10).toByte()
                    val base = pcr90k and 0x1FFFFFFFFL
                    pkt[6] = (base ushr 25).toByte()
                    pkt[7] = (base ushr 17).toByte()
                    pkt[8] = (base ushr 9).toByte()
                    pkt[9] = (base ushr 1).toByte()
                    pkt[10] = (((base and 1).toInt() shl 7) or 0x7E).toByte()
                    pkt[11] = 0
                    o = 12 + stuff
                } else if (stuff == 1) {
                    pkt[4] = 0
                    o = 5
                } else {
                    pkt[4] = (stuff - 1).toByte()
                    pkt[5] = if (first && key) 0x40 else 0
                    o = 4 + stuff
                }
            }
            // copy n bytes of the PES (header first, then data)
            var left = n
            var src = sent
            while (left > 0) {
                if (src < h.size) {
                    val k = minOf(left, h.size - src)
                    System.arraycopy(h, src, pkt, o, k); o += k; src += k; left -= k
                } else {
                    val k = left
                    System.arraycopy(data, src - h.size, pkt, o, k); o += k; src += k; left -= k
                }
            }
            sent += n
            first = false
            emit()
        }
    }
}
