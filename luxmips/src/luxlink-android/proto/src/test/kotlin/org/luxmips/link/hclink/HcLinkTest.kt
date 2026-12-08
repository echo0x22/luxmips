// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.hclink

import org.luxmips.link.util.be32
import org.luxmips.link.util.putBe32
import java.io.InputStream
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

/**
 * A stock HiChip receiver as PROTOCOL.md 9.1 describes it: TCP 8980, connect back to 8981/8982,
 * SETV answer in one write, PINGs with a 4-byte payload, a length-framed reader.
 */
class FakeHcReceiver(private val videoPort: Int, private val audioPort: Int, private val setv: HcSetv) : AutoCloseable {
    val main = ServerSocket(0, 5, InetAddress.getLoopbackAddress())
    val fromPhone = LinkedBlockingQueue<HcPacket>()
    val video = LinkedBlockingQueue<HcPacket>()
    val audio = LinkedBlockingQueue<HcPacket>()
    val setrChecks = LinkedBlockingQueue<Int>()
    @Volatile var sock: Socket? = null

    fun start(answerSetr: Boolean = true) = Thread {
        val s = main.accept(); sock = s
        // Connect back, retrying (the phone's listeners may lag).
        fun back(port: Int, q: LinkedBlockingQueue<HcPacket>) = Thread {
            var c: Socket? = null
            for (i in 0 until 50) { try { c = Socket(InetAddress.getLoopbackAddress(), port); break } catch (e: Exception) { Thread.sleep(50) } }
            val inp = c!!.getInputStream()
            while (true) q.add(HcPacket.read(inp) ?: break)
        }.apply { isDaemon = true; start() }
        back(videoPort, video); back(audioPort, audio)
        val inp: InputStream = s.getInputStream()
        Thread { while (true) { Thread.sleep(1000); try { s.getOutputStream().write(HcPacket.encode(HcType.PING, ByteArray(4), 0)) } catch (e: Exception) { break } } }
            .apply { isDaemon = true; start() }
        while (true) {
            val p = HcPacket.read(inp) ?: break
            fromPhone.add(p)
            if (p.type == HcType.SETR) {
                setrChecks.add(p.check)
                if (answerSetr) s.getOutputStream().write(HcPacket.encode(HcType.SETV, HcSetv.encode(setv), 0))
            }
        }
    }.apply { isDaemon = true; start() }

    override fun close() { main.close(); sock?.close() }
}

class HcLinkTest {
    private val setv = HcSetv(2, 0, true, "HC-PROJ", 20250101, "", 0, 0, 0, 0, 60, 8_000_000)

    @Test fun framing() {
        val b = HcPacket.encode(HcType.SETR, ByteArray(4), 7)
        assertEquals(20, b.be32(0)); assertEquals(7, b.be32(4)); assertEquals(0x52544553, b.be32(8)); assertEquals(1, b.be32(12))
        assertEquals(0, HcPacket.encode(HcType.PING, ByteArray(0), 1).be32(12))
        // Two packets in one read and one packet split over reads: the framed reader takes both.
        val two = HcPacket.encode(HcType.PING, ByteArray(4), 1) + HcPacket.encode(HcType.STOP, byteArrayOf(9), 2)
        val inp = two.inputStream()
        assertEquals(HcType.PING, HcPacket.read(inp)!!.type)
        val stop = HcPacket.read(inp)!!
        assertEquals(HcType.STOP, stop.type); assertContentEquals(byteArrayOf(9), stop.payload)
        assertEquals(null, HcPacket.read(inp))
        assertEquals(HcType.UNK, HcType.of(0x12345678))
    }

    @Test fun setvAndSettings() {
        val v = HcSetv.parse(HcSetv.encode(setv))
        assertEquals(setv, v)
        assertEquals(1280 to 720, v.size(landscape = true))
        assertEquals(720 to 1280, v.size(landscape = false))
        assertEquals(60, HcSetv.parse(HcSetv.encode(setv.copy(fps = 0))).fpsOrDefault)
        // A short (304-byte) SETV is valid; the optional fields read as 0.
        val short = HcSetv.parse(HcSetv.encode(setv).copyOf(304))
        assertEquals(0, short.codec); assertEquals(16_000_000, short.bitrateOrDefault)
        assertEquals(HcSettings(1, 1, 1, 1), HcSettings.parse(HcSettings(1, 1, 1, 1).encode()))
        assertEquals(HcSettings(0, 0, 0, 0), HcSettings.parse(HcSettings(9, 9, 9, 9).encode()), "out-of-range values become 0")
    }

    @Test fun qrAndPasswordAndAnnouncement() {
        val pw = HcQr.obfuscate("s3cret-пароль")
        assertEquals("s3cret-пароль", HcQr.deobfuscate(pw))
        val q = HcQr.parse("http://hclink/?m=p2p&n=VF%20320&a=aa:bb:cc:dd:ee:ff#x")!!
        assertTrue(q.isP2p); assertEquals("VF 320", q.name); assertEquals("aa:bb:cc:dd:ee:ff", q.p2pMac)
        assertEquals(null, HcQr.parse("http://x/?m=usb"))
        assertEquals("plain", HcQr.deobfuscate("plain"))
        val a = HcDiscovery.parse("""{"device_name":"VF320","service_name":"hclink","service_port":8980}""", "10.0.0.5")!!
        assertEquals("VF320", a.deviceName); assertEquals("8980", a.servicePort); assertEquals("10.0.0.5", a.host)
        assertEquals(null, HcDiscovery.parse("""{"device_name":""}""", "x"))
        assertEquals(null, HcDiscovery.parse("not json", "x"))
    }

    private fun freePort() = ServerSocket(0).use { it.localPort }

    @Test fun sessionAgainstAStockReceiver() {
        val vp = freePort(); val ap = freePort()
        val rx = FakeHcReceiver(vp, ap, setv)
        rx.start()
        val device = LinkedBlockingQueue<HcSetv>()
        val ended = CountDownLatch(1)
        val videoReady = CountDownLatch(1)
        val s = HcLinkSender(HcLinkSender.Config("127.0.0.1", mainPort = rx.main.localPort, videoPort = vp, audioPort = ap,
            bindAddress = InetAddress.getLoopbackAddress()), object : HcLinkSender.Events {
            override fun onDevice(setv: HcSetv) { device.add(setv) }
            override fun onVideoReady() { videoReady.countDown() }
            override fun onEnd(reason: String) { ended.countDown() }
        })
        s.start()
        assertEquals(1, rx.setrChecks.poll(3, TimeUnit.SECONDS), "SETR carries check = 1")
        val v = device.poll(3, TimeUnit.SECONDS)
        assertNotNull(v); assertEquals("HC-PROJ", v.product)
        assertTrue(videoReady.await(3, TimeUnit.SECONDS))
        s.sendSinf(true, 1280, 720, 2400, 1080)
        val sps = byteArrayOf(0, 0, 0, 1, 0x67, 1, 2, 3, 0, 0, 0, 1, 0x68, 4)
        s.sendVideo(sps, key = false, codecConfig = true)
        val idr = byteArrayOf(0, 0, 0, 1, 0x65, 9, 9, 9)
        s.sendVideo(idr, key = true, codecConfig = false)
        s.sendVideo(byteArrayOf(0, 0, 0, 1, 0x41, 5), key = false, codecConfig = false)
        val sinf = rx.video.poll(2, TimeUnit.SECONDS)!!
        assertEquals(HcType.SINF, sinf.type); assertEquals(1, sinf.payload.be32(0)); assertEquals(1280, sinf.payload.be32(4))
        val first = rx.video.poll(2, TimeUnit.SECONDS)!!
        assertEquals(HcType.VID, first.type); assertContentEquals(sps, first.payload, "codec config first")
        // The parameter sets again in front of the key frame.
        assertContentEquals(sps, rx.video.poll(2, TimeUnit.SECONDS)!!.payload)
        assertContentEquals(idr, rx.video.poll(2, TimeUnit.SECONDS)!!.payload)
        assertEquals(0x41, rx.video.poll(2, TimeUnit.SECONDS)!!.payload[4].toInt())
        s.sendAudio(ByteArray(3840) { 3 })
        val aud = rx.audio.poll(2, TimeUnit.SECONDS)!!
        assertEquals(HcType.AUD, aud.type); assertEquals(3840, aud.payload.size)
        // PINGs from the phone every second, empty as the stock app sends them.
        Thread.sleep(1200)
        val pings = rx.fromPhone.filter { it.type == HcType.PING }
        assertTrue(pings.isNotEmpty() && pings.all { it.payload.isEmpty() })
        // The receiver's settings: echoed as a full SETS.
        rx.sock!!.getOutputStream().write(HcPacket.encode(HcType.SETC, ByteArray(4).also { it.putBe32(0, 1) }, 0))
        var sets: HcPacket? = null
        val until = System.currentTimeMillis() + 2000
        while (sets == null && System.currentTimeMillis() < until) sets = rx.fromPhone.firstOrNull { it.type == HcType.SETS } ?: run { Thread.sleep(50); null }
        assertEquals(HcSettings(0, 1, 0, 0), HcSettings.parse(sets!!.payload))
        s.close()
        assertTrue(ended.await(2, TimeUnit.SECONDS))
        rx.close()
    }

    @Test fun listenersRefuseOtherAddresses() {
        val vp = freePort(); val ap = freePort()
        val rx = FakeHcReceiver(vp, ap, setv)
        // Another host (127.0.0.2) grabs the video port first: it must not get the screen.
        val s = HcLinkSender(HcLinkSender.Config("127.0.0.1", mainPort = rx.main.localPort, videoPort = vp, audioPort = ap), object : HcLinkSender.Events {
            override fun onDevice(setv: HcSetv) {}
            override fun onEnd(reason: String) {}
        })
        s.start()
        Thread.sleep(300)
        val intruder = Socket()
        intruder.bind(InetSocketAddress("127.0.0.2", 0))
        intruder.connect(InetSocketAddress("127.0.0.1", vp))
        assertEquals(-1, intruder.getInputStream().read(), "closed at once")
        rx.start()
        Thread.sleep(800)
        s.sendSinf(false, 720, 1280, 1080, 2400)
        assertEquals(HcType.SINF, rx.video.poll(3, TimeUnit.SECONDS)?.type, "the receiver itself still connects")
        s.close(); rx.close()
    }

    @Test fun handshakeGivesUpAfterFourSetr() {
        val vp = freePort(); val ap = freePort()
        val rx = FakeHcReceiver(vp, ap, setv)
        rx.start(answerSetr = false)
        val ended = LinkedBlockingQueue<String>()
        val s = HcLinkSender(HcLinkSender.Config("127.0.0.1", mainPort = rx.main.localPort, videoPort = vp, audioPort = ap), object : HcLinkSender.Events {
            override fun onDevice(setv: HcSetv) {}
            override fun onEnd(reason: String) { ended.add(reason) }
        })
        s.start()
        val r = ended.poll(25, TimeUnit.SECONDS)
        assertNotNull(r); assertTrue(r.contains("SETV"))
        assertEquals(4, rx.setrChecks.size, "SETR at 0, 5, 10 and 15 s")
        rx.close()
    }
}
