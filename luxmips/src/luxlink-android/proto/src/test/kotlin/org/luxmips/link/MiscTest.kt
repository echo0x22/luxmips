// SPDX-License-Identifier: GPL-2.0-only
// Tests of the smaller protocol pieces: mDNS messages, transport selection, H.264 helpers, AutoBitrate.
package org.luxmips.link

import org.luxmips.link.discovery.Dns
import org.luxmips.link.discovery.Lxc2Probe
import org.luxmips.link.select.Device
import org.luxmips.link.select.Situation
import org.luxmips.link.select.Transport
import org.luxmips.link.select.TransportSelector
import org.luxmips.link.ts.H264
import org.luxmips.link.util.ByteWriter
import org.luxmips.link.util.PacingStats
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertTrue

class DnsTest {
    /** An answer shaped like luxmiracast's mdns_build(): PTR + SRV + TXT + A, names compressed. */
    private fun answer(): ByteArray {
        val w = ByteWriter()
        w.be16(0).be16(0x8400).be16(0).be16(4).be16(0).be16(0)
        fun label(s: String) { for (l in s.split('.')) { w.u8(l.length).bytes(l.toByteArray()) }; w.u8(0) }
        val svcAt = w.size
        label("_display._tcp.local")
        w.be16(Dns.PTR).be16(1).be32(120)
        val instLen = 1 + "VF320 LuxMIPS".length + 2
        w.be16(instLen)
        val instAt = w.size
        w.u8("VF320 LuxMIPS".length).bytes("VF320 LuxMIPS".toByteArray()).u8(0xC0).u8(svcAt)
        w.u8(0xC0).u8(instAt).be16(Dns.SRV).be16(0x8001).be32(120)
        val host = "luxmips.local"
        w.be16(6 + host.length + 2)
        w.be16(0).be16(0).be16(7250)
        val hostAt = w.size
        label(host)
        w.u8(0xC0).u8(instAt).be16(Dns.TXT).be16(0x8001).be32(120)
        val txt = "p2pMAC=aa:bb:cc:dd:ee:ff"
        w.be16(txt.length + 1).u8(txt.length).bytes(txt.toByteArray())
        w.u8(0xC0).u8(hostAt).be16(Dns.A).be16(0x8001).be32(120).be16(4).bytes(byteArrayOf(192.toByte(), 168.toByte(), 90, 4))
        return w.toByteArray()
    }

    @Test fun parsesAnAnswerWithCompression() {
        val m = Dns.parse(answer())
        assertTrue(m.response)
        val ptr = m.records.filterIsInstance<Dns.Record.Ptr>().single()
        assertEquals("VF320 LuxMIPS._display._tcp.local", ptr.target)
        val srv = m.records.filterIsInstance<Dns.Record.Srv>().single()
        assertEquals(7250, srv.port); assertEquals("luxmips.local", srv.target)
        assertEquals("aa:bb:cc:dd:ee:ff", m.records.filterIsInstance<Dns.Record.Txt>().single().entries["p2pMAC"])
        assertEquals("10.20.90.4", m.records.filterIsInstance<Dns.Record.Addr>().single().address.hostAddress)
    }

    @Test fun query() {
        val q = Dns.query(listOf(Dns.Question("_display._tcp.local", Dns.PTR, true)))
        val m = Dns.parse(q)
        assertEquals(false, m.response)
        assertEquals(Dns.Question("_display._tcp.local", Dns.PTR, true), m.questions.single())
    }

    @Test fun lxc2Replies() {
        assertEquals(Lxc2Probe.Receiver("10.0.0.9", 7330, 7380, "abcd", "VF320 LuxMIPS"),
            Lxc2Probe.parse("LXC2 2 7330 7380 abcd 10.0.0.9 VF320 LuxMIPS", "10.0.0.1"))
        assertEquals("10.0.0.1", Lxc2Probe.parse("LXC2 1 7330 7380 abcd VF320", "10.0.0.1")!!.host)
        assertEquals(null, Lxc2Probe.parse("HTTP/1.1 200", "x"))
    }
}

class SelectorTest {
    private val lan = Situation(onLan = true, wifiDirect = true, audioCapture = true)
    private val noLan = Situation(onLan = false, wifiDirect = true, audioCapture = true)

    @Test fun luxmipsOnTheSameNetworkGetsMiracastLan() {
        val d = Device("luxmips.local", "luxmips", host = "10.20.90.4", luxmips = true, p2pMac = "aa:bb")
        val c = TransportSelector.best(d, lan.copy(remotePaired = true))!!
        assertEquals(Transport.MIRACAST_LAN, c.transport)
        assertEquals(null, c.needs, "the paired remote opens Miracast")
        assertTrue(TransportSelector.best(d, lan)!!.needs!!.contains("Miracast"), "unpaired: the user opens it")
    }

    @Test fun stockHiChipGetsHcLink() {
        val d = Device("hc:HC", "HC", host = "192.168.1.30", hclink = true)
        assertEquals(Transport.HCLINK_LAN, TransportSelector.best(d, lan)!!.transport)
    }

    @Test fun noSharedNetworkFallsBackToWifiDirect() {
        val d = Device("luxmips.local", "luxmips", host = "10.20.90.4", luxmips = true, p2pMac = "aa:bb", p2pSink = true)
        assertEquals(Transport.MIRACAST_P2P, TransportSelector.best(d, noLan)!!.transport)
        val h = Device("hcqr:X", "X", p2pMac = "aa", hclinkP2pName = "X")
        assertEquals(Transport.HCLINK_P2P, TransportSelector.best(h, noLan)!!.transport)
        assertEquals(null, TransportSelector.best(h, noLan.copy(wifiDirect = false)))
    }

    @Test fun overrideWinsWhenPossible() {
        val d = Device("luxmips.local", "luxmips", host = "10.20.90.4", luxmips = true, p2pMac = "aa:bb", p2pSink = true)
        assertEquals(Transport.MIRACAST_P2P, TransportSelector.best(d, lan, Transport.MIRACAST_P2P)!!.transport)
        // An override that is impossible now is ignored.
        assertEquals(Transport.MIRACAST_LAN, TransportSelector.best(d, lan, Transport.HCLINK_LAN)!!.transport)
    }

    @Test fun mergeKeepsWhatEachSourceKnows() {
        val a = Device("luxmips.local", "luxmips", host = "10.20.90.4", luxmips = true, remotePort = 8320)
        val b = Device("x", "VF320 LuxMIPS", host = "10.20.90.4", miracastLan = true, p2pMac = "aa")
        val m = a.merge(b)
        assertTrue(m.luxmips && m.miracastLan); assertEquals(8320, m.remotePort); assertEquals("aa", m.p2pMac); assertEquals("luxmips.local", m.key)
    }
}

class H264Test {
    private fun nal(t: Int, vararg b: Int) = byteArrayOf(0, 0, 0, 1, t.toByte()) + b.map { it.toByte() }.toByteArray()

    @Test fun splitsAccessUnits() {
        val sps = nal(0x67, 1, 2); val pps = nal(0x68, 3)
        val idr = nal(0x65, 0x88, 1)             // first_mb_in_slice = 0 (first bit set)
        val p1 = nal(0x41, 0x9a, 2); val p1b = nal(0x41, 0x12, 3)   // a second slice of the same picture
        val p2 = nal(0x41, 0x9a, 4)
        val aus = H264.splitAccessUnits(sps + pps + idr + p1 + p1b + p2)
        assertEquals(3, aus.size)
        assertContentEquals(sps + pps + idr, aus[0]); assertContentEquals(p1 + p1b, aus[1]); assertContentEquals(p2, aus[2])
        assertTrue(H264.isKey(aus[0])); assertTrue(H264.hasSps(aus[0])); assertEquals(listOf(1, 1), H264.types(aus[1]))
    }

    @Test fun avccToAnnexBAndConfig() {
        val avcc = byteArrayOf(0, 0, 0, 2, 0x65, 1, 0, 0, 0, 1, 0x41)
        assertContentEquals(byteArrayOf(0, 0, 0, 1, 0x65, 1, 0, 0, 0, 1, 0x41), H264.toAnnexB(avcc))
        val cfg = nal(0x67, 1) + nal(0x68, 2)
        val key = nal(0x65, 0x88)
        assertContentEquals(cfg + key, H264.withConfig(key, cfg))
        assertContentEquals(cfg + key, H264.withConfig(cfg + key, cfg), "no second copy")
        assertContentEquals(key, H264.stripAud(H264.AUD + key))
    }

    @Test fun pacing() {
        val p = PacingStats()
        var w: PacingStats.Window? = null
        for (i in 0..61) w = p.frame(i * 16_667L, 10_000, i == 0, 3000) ?: w
        assertEquals(60.0, w!!.fps, 0.5)
        assertEquals(16.7, w.p50Ms, 0.1)
        assertEquals(0, w.lateFrames)
        assertEquals(3.0, w.latencyP50Ms, 0.01)
    }
}

class AutoBitrateTest {
    @Test fun startsFromTheLinkFallsOnLossAndClimbsBack() {
        val b = org.luxmips.link.util.AutoBitrate()
        b.link(144, 0, first = true)                       // a 144 Mbit/s Wi-Fi link
        assertEquals(8_000_000, b.cap)
        assertEquals(8_000_000, b.rate)                   // 36 Mbit/s capped at the 720p limit
        b.loss(300)                                        // the sink's first key-frame request: no loss
        assertEquals(8_000_000, b.rate)
        b.loss(3000)
        assertEquals(5_600_000, b.rate)
        b.loss(3200)                                       // the same burst: no second step
        assertEquals(5_600_000, b.rate)
        var t = 3000L
        var changed = 0
        while (t < 6000) { t += 1000; if (b.tick(t)) changed++ }
        assertEquals(0, changed, "no climb within 4 s of a loss")
        while (t < 40_000) { t += 1000; b.tick(t) }
        assertEquals(8_000_000, b.rate, "back at the cap after a calm half minute")
    }

    @Test fun aSlowLinkCapsItAndAManualLimitWins() {
        val b = org.luxmips.link.util.AutoBitrate()
        b.link(13, -10_000, first = true)                   // a weak link: 6.5 Mbit/s cap, 3.25 start
        assertEquals(6_500_000, b.cap); assertEquals(3_250_000, b.rate)
        b.manualCap = 4_000_000
        var t = 0L
        while (t < 30_000) { t += 1000; b.tick(t) }
        assertEquals(4_000_000, b.rate)
        b.rtt(5, t); b.rtt(90, t + 10)                      // one late ping: ignored
        assertEquals(4_000_000, b.rate)
        b.rtt(95, t + 400)                                  // two in a row: congestion
        assertEquals(2_800_000, b.rate)
        repeat(20) { b.loss(t + 1000L * it) }
        assertEquals(1_500_000, b.rate, "never below the floor")
    }
}
