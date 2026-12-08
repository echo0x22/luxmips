// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.ts

import kotlin.random.Random
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertTrue

/**
 * The muxer against a demuxer that decides "frame complete" exactly as luxmiracast's media.c does:
 * the PES length when there is one, else an adaptation field with stuffing beyond its fields.
 */
class TsMuxerTest {
    class SinkLikeDemux {
        var pmtPid = -1; var vpid = -1; var apid = -1; var apType = -1
        val cc = HashMap<Int, Int>()
        val frames = ArrayList<ByteArray>()
        val audio = ArrayList<ByteArray>()
        var pcrs = 0
        var ccErrors = 0
        var badCrc = 0
        private var cur: java.io.ByteArrayOutputStream? = null
        private var expect = 0
        private var aCur: java.io.ByteArrayOutputStream? = null
        private var aExpect = 0
        var earlyByStuffing = 0
        var byLength = 0

        fun packet(p: ByteArray) {
            assertEquals(0x47, p[0].toInt() and 0xff)
            val pusi = p[1].toInt() and 0x40 != 0
            val pid = ((p[1].toInt() and 0x1f) shl 8) or (p[2].toInt() and 0xff)
            val afc = (p[3].toInt() ushr 4) and 3
            val c = p[3].toInt() and 15
            cc[pid]?.let { if (c != (it + 1) and 15) ccErrors++ }
            cc[pid] = c
            var off = 4
            var stuffed = false
            if (afc and 2 != 0) {
                val al = p[4].toInt() and 0xff
                var need = 1
                if (al > 0) {
                    val fl = p[5].toInt() and 0xff
                    if (fl and 0x10 != 0) pcrs++
                    need += (if (fl and 0x10 != 0) 6 else 0) + (if (fl and 0x08 != 0) 6 else 0) + (if (fl and 0x04 != 0) 1 else 0)
                    stuffed = al > need
                }
                off = 5 + al
            }
            if (afc and 1 == 0 || off >= 188) return
            val pl = p.copyOfRange(off, 188)
            when {
                pid == 0 -> if (pusi) { section(pl); pmtPid = ((pl[11].toInt() and 0x1f) shl 8) or (pl[12].toInt() and 0xff) }
                pid == pmtPid -> if (pusi) {
                    section(pl)
                    val s = pl.copyOfRange(1, pl.size)
                    val len = ((s[1].toInt() and 0x0f) shl 8) or (s[2].toInt() and 0xff)
                    val pil = ((s[10].toInt() and 0x0f) shl 8) or (s[11].toInt() and 0xff)
                    var i = 12 + pil
                    while (i + 5 <= 3 + len - 4) {
                        val type = s[i].toInt() and 0xff
                        val epid = ((s[i + 1].toInt() and 0x1f) shl 8) or (s[i + 2].toInt() and 0xff)
                        if (type == 0x1b) vpid = epid else { apid = epid; apType = type }
                        i += 5 + (((s[i + 3].toInt() and 0x0f) shl 8) or (s[i + 4].toInt() and 0xff))
                    }
                }
                pid == vpid -> {
                    if (pusi) {
                        cur?.let { frames.add(it.toByteArray()) }          // the next PES start (would be a late finish)
                        val plen = ((pl[4].toInt() and 0xff) shl 8) or (pl[5].toInt() and 0xff)
                        val hl = 9 + (pl[8].toInt() and 0xff)
                        expect = if (plen != 0) plen - 3 - (pl[8].toInt() and 0xff) else 0
                        cur = java.io.ByteArrayOutputStream().apply { write(pl, hl, pl.size - hl) }
                    } else cur?.write(pl)
                    val c2 = cur
                    if (c2 != null && expect != 0 && c2.size() >= expect) { frames.add(c2.toByteArray().copyOf(expect)); cur = null; byLength++ }
                    else if (c2 != null && stuffed) { frames.add(c2.toByteArray()); cur = null; earlyByStuffing++ }
                }
                pid == apid -> {
                    if (pusi) {
                        val plen = ((pl[4].toInt() and 0xff) shl 8) or (pl[5].toInt() and 0xff)
                        val hl = 9 + (pl[8].toInt() and 0xff)
                        aExpect = plen - 3 - (pl[8].toInt() and 0xff)
                        aCur = java.io.ByteArrayOutputStream().apply { write(pl, hl, pl.size - hl) }
                    } else aCur?.write(pl)
                    val a = aCur
                    if (a != null && a.size() >= aExpect) { audio.add(a.toByteArray().copyOf(aExpect)); aCur = null }
                }
            }
        }

        private fun section(pl: ByteArray) {
            val s = pl.copyOfRange(1 + (pl[0].toInt() and 0xff), pl.size)
            val len = ((s[1].toInt() and 0x0f) shl 8) or (s[2].toInt() and 0xff)
            if (TsMuxer.crc32(s, 0, 3 + len) != 0) badCrc++       // CRC over the section including its CRC is 0
        }
    }

    private fun fakeAu(size: Int, key: Boolean, r: Random): ByteArray {
        val b = r.nextBytes(size)
        // Annex-B with one slice NAL; no 00 00 0x inside (emulation prevention would ensure it).
        for (i in b.indices) if (b[i].toInt() == 0) b[i] = 1
        b[0] = 0; b[1] = 0; b[2] = 0; b[3] = 1; b[4] = if (key) 0x65 else 0x41
        return b
    }

    private fun run(sizes: List<Int>, audio: TsMuxer.Audio = TsMuxer.Audio.AAC): Pair<SinkLikeDemux, List<ByteArray>> {
        val d = SinkLikeDemux()
        val mux = TsMuxer(audio, object : TsMuxer.Sink {
            override fun packet(pkt: ByteArray) = d.packet(pkt.copyOf())
            override fun endOfUnit() {}
        })
        val r = Random(7)
        val sent = ArrayList<ByteArray>()
        for ((i, n) in sizes.withIndex()) {
            val au = fakeAu(n, i == 0, r)
            sent.add(au)
            mux.writeVideo(au, 90_000L + i * 1500, 90_000L + i * 1500 - 4500, i == 0, i * 16_667L)
            if (audio != TsMuxer.Audio.NONE) mux.writeAudio(r.nextBytes(371), 90_000L + i * 1500, i * 16_667L)
        }
        return d to sent
    }

    @Test fun framesCompleteWithTheirLastPacket() {
        val sizes = listOf(120, 176, 177, 183, 184, 185, 1000, 18_000, 65_000) + (65_400..65_800 step 37) + (150_000..150_190) + listOf(300_000)
        val (d, sent) = run(sizes)
        assertEquals(0, d.ccErrors, "continuity")
        assertEquals(0, d.badCrc, "PSI CRC")
        assertEquals(sent.size, d.frames.size, "every frame finished without waiting for the next")
        for ((i, f) in d.frames.withIndex()) {
            val body = H264.stripAud(f)
            assertContentEquals(sent[i], body, "frame $i (${sent[i].size} bytes)")
        }
        assertTrue(d.earlyByStuffing > 0 && d.byLength > 0)
        assertEquals(sent.size, d.pcrs, "a PCR with every video frame")
        assertEquals(0x0F, d.apType)
        assertEquals(sent.size, d.audio.size)
    }

    @Test fun lpcmHeaderAndStreamType() {
        val d = SinkLikeDemux()
        val mux = TsMuxer(TsMuxer.Audio.LPCM, object : TsMuxer.Sink {
            override fun packet(pkt: ByteArray) = d.packet(pkt.copyOf())
            override fun endOfUnit() {}
        })
        mux.writeVideo(fakeAu(500, true, Random(1)), 1000, 900, true, 0)
        val pcm = ByteArray(1920) { it.toByte() }
        mux.writeAudio(pcm, 1000, 0)
        assertEquals(0x83, d.apType)
        val a = d.audio.single()
        assertContentEquals(byteArrayOf(0xA0.toByte(), 0x06, 0x00, 0x11), a.copyOf(4), "WFD LPCM header: 16 bit, 48 kHz, stereo")
        assertContentEquals(pcm, a.copyOfRange(4, a.size))
    }

    @Test fun rtpGroupsSevenPacketsAndFlushesEachUnit() {
        val out = ArrayList<ByteArray>()
        val rtp = RtpTsPacketizer(0x1234, { 42 }) { b, n -> out.add(b.copyOf(n)) }
        val mux = TsMuxer(TsMuxer.Audio.NONE, rtp)
        mux.writeVideo(fakeAu(10_000, true, Random(2)), 1000, 900, true, 0)
        val packets = mux.packets
        assertTrue(out.all { (it.size - 12) % 188 == 0 && it.size <= 12 + 7 * 188 })
        assertEquals(packets.toInt(), out.sumOf { (it.size - 12) / 188 })
        assertTrue(out.last().size < 12 + 7 * 188 || packets % 7 == 0L, "the tail went out at once")
        for (i in 1 until out.size) {
            val s0 = ((out[i - 1][2].toInt() and 255) shl 8) or (out[i - 1][3].toInt() and 255)
            val s1 = ((out[i][2].toInt() and 255) shl 8) or (out[i][3].toInt() and 255)
            assertEquals((s0 + 1) and 0xffff, s1)
        }
        assertEquals(0x80, out[0][0].toInt() and 0xff)
        assertEquals(33, out[0][1].toInt())
    }

    @Test fun adtsRoundTrip() {
        val raw = Random(3).nextBytes(300)
        val f = Adts.frame(raw, 48000, 2)
        assertEquals(0xFF, f[0].toInt() and 0xff)
        assertEquals(3, (f[2].toInt() ushr 2) and 15, "48 kHz index")
        val back = Adts.split(f + Adts.frame(raw, 48000, 2))
        assertEquals(2, back.size)
        assertContentEquals(raw, back[0].copyOfRange(7, back[0].size))
    }
}
