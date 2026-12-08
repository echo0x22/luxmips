// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.ts

import java.io.IOException

/** H.264 Annex-B helpers: NAL scanning, key frames, parameter sets, access-unit splitting. */
object H264 {
    const val NAL_SLICE = 1
    const val NAL_IDR = 5
    const val NAL_SEI = 6
    const val NAL_SPS = 7
    const val NAL_PPS = 8
    const val NAL_AUD = 9

    /** Access unit delimiter, primary_pic_type 7 (any slice type). Required in MPEG-TS by H.222.0. */
    val AUD = byteArrayOf(0, 0, 0, 1, 9, 0xF0.toByte())

    /** One NAL: [start] is the first byte after the start code, [end] is exclusive. */
    data class Nal(val type: Int, val start: Int, val end: Int, val codeStart: Int)

    fun nals(b: ByteArray, off: Int = 0, len: Int = b.size - off): List<Nal> {
        val out = ArrayList<Nal>(8)
        val lim = off + len
        var i = off
        var cur = -1
        var curCode = -1
        while (i + 2 < lim) {
            if (b[i].toInt() == 0 && b[i + 1].toInt() == 0 && b[i + 2].toInt() == 1) {
                val code = if (i > off && b[i - 1].toInt() == 0) i - 1 else i
                if (cur >= 0) out.add(Nal(b[cur].toInt() and 0x1f, cur, trimZeros(b, cur, code), curCode))
                cur = i + 3
                curCode = code
                i += 3
            } else i++
        }
        if (cur in off until lim) out.add(Nal(b[cur].toInt() and 0x1f, cur, lim, curCode))
        return out
    }

    private fun trimZeros(b: ByteArray, start: Int, end: Int): Int {
        var e = end
        while (e > start && b[e - 1].toInt() == 0) e--
        return e
    }

    fun types(b: ByteArray): List<Int> = nals(b).map { it.type }
    fun isKey(b: ByteArray): Boolean = nals(b).any { it.type == NAL_IDR }
    fun hasSps(b: ByteArray): Boolean = nals(b).any { it.type == NAL_SPS }

    fun isAnnexB(d: ByteArray): Boolean =
        d.size >= 3 && d[0].toInt() == 0 && d[1].toInt() == 0 &&
            (d[2].toInt() == 1 || (d[2].toInt() == 0 && d.size >= 4 && d[3].toInt() == 1))

    /** Encoders normally give Annex-B; some return 4-byte length prefixes (AVCC). Convert in place. */
    fun toAnnexB(d: ByteArray): ByteArray {
        if (isAnnexB(d)) return d
        var o = 0
        while (o + 4 <= d.size) {
            val n = ((d[o].toInt() and 255) shl 24) or ((d[o + 1].toInt() and 255) shl 16) or
                ((d[o + 2].toInt() and 255) shl 8) or (d[o + 3].toInt() and 255)
            if (n <= 0 || n > d.size - o - 4) throw IOException("invalid AVC access unit")
            d[o] = 0; d[o + 1] = 0; d[o + 2] = 0; d[o + 3] = 1
            o += 4 + n
        }
        if (o != d.size || o == 0) throw IOException("truncated AVC access unit")
        return d
    }

    /** Drop a leading access unit delimiter (the muxer decides whether to add its own). */
    fun stripAud(b: ByteArray): ByteArray {
        val n = nals(b)
        if (n.isEmpty() || n[0].type != NAL_AUD) return b
        val next = if (n.size > 1) n[1].codeStart else b.size
        return b.copyOfRange(next, b.size)
    }

    /** SPS+PPS (Annex-B) in front of a key frame that lacks them. */
    fun withConfig(au: ByteArray, config: ByteArray?): ByteArray {
        if (config == null || config.isEmpty() || hasSps(au)) return au
        return config + au
    }

    /** first_mb_in_slice == 0, i.e. the first bit of the slice header's ue(v) is 1. */
    private fun firstSliceOfPicture(b: ByteArray, n: Nal): Boolean = n.end > n.start + 1 && (b[n.start + 1].toInt() and 0x80) != 0

    /** Split a raw .h264 elementary stream (Annex-B) into access units (for the laptop tools). */
    fun splitAccessUnits(stream: ByteArray): List<ByteArray> {
        val out = ArrayList<ByteArray>()
        val all = nals(stream)
        var auStart = -1
        var sawSlice = false
        for (n in all) {
            val slice = n.type == NAL_SLICE || n.type == NAL_IDR
            val begins = when {
                n.type == NAL_AUD -> true
                n.type in NAL_SEI..NAL_PPS -> sawSlice
                slice -> sawSlice && firstSliceOfPicture(stream, n)
                else -> false
            }
            if (begins && auStart >= 0) {
                out.add(stream.copyOfRange(auStart, n.codeStart))
                auStart = -1
                sawSlice = false
            }
            if (auStart < 0) auStart = n.codeStart
            if (slice) sawSlice = true
        }
        if (auStart >= 0) out.add(stream.copyOfRange(auStart, stream.size))
        return out
    }
}
