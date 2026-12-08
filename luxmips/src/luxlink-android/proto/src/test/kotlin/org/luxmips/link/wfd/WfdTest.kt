// SPDX-License-Identifier: GPL-2.0-only
// Wi-Fi Display tests: the sink's capabilities, RTSP messages, and the Miracast sender against a
// fake sink.
package org.luxmips.link.wfd

import org.luxmips.link.ts.H264
import org.luxmips.link.ts.TsMuxerTest
import java.io.ByteArrayInputStream
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import kotlin.random.Random
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertTrue

/** luxmiracast's M3 answer (luxmiracast.c video_formats(), 720p60 native). */
const val LUX_M3 = "wfd_video_formats: 30 00 02 02 00008c6b 00000000 00000000 00 0000 0000 00 none none, " +
    "01 02 00008c6b 00000000 00000000 00 0000 0000 00 none none\r\n" +
    "wfd_audio_codecs: LPCM 00000002 00, AAC 00000001 00\r\n" +
    "wfd_client_rtp_ports: RTP/AVP/UDP;unicast 1028 0 mode=play\r\n" +
    "wfd_idr_request_capability: 1\r\n"

class WfdCapsTest {
    @Test fun luxmiracastGets720p60HighAac() {
        val c = WfdChooser.choose(RtspMessage.parseParams(LUX_M3), WfdPrefs())
        assertEquals(6, c.mode.index)
        assertEquals(VideoFormats.PROFILE_CHP, c.profile)
        assertEquals(VideoFormats.LEVEL_32, c.level)
        assertEquals(WfdAudio.AAC, c.audio)
        assertEquals(1028, c.rtpPort)
        assertTrue(c.idrRequests)
        assertEquals("00 00 02 02 00000040 00000000 00000000 00 0000 0000 00 none none", c.videoLine)
        assertEquals(6, VideoFormats.parse("30 00 02 02 00008c6b 00000000 00000000 00 0000 0000 00 none none")!!.nativeCea)
    }

    @Test fun fallbacks() {
        // A baseline-only sink without 720p60: 720p30 CBP; LPCM when asked and offered.
        val m = mapOf("wfd_video_formats" to "00 00 01 01 00000021 00000000 00000000 00 0000 0000 00 none none",
            "wfd_audio_codecs" to "LPCM 00000002 00, AAC 00000001 00")
        val c = WfdChooser.choose(m, WfdPrefs(audio = WfdAudio.LPCM))
        assertEquals(5, c.mode.index)
        assertEquals(VideoFormats.PROFILE_CBP, c.profile)
        assertEquals(VideoFormats.LEVEL_31, c.level)
        assertEquals(WfdAudio.LPCM, c.audio)
        // No audio offered: none; nothing parsable: the mandatory 640x480p60.
        val d = WfdChooser.choose(mapOf("wfd_video_formats" to "none"), WfdPrefs())
        assertEquals(0, d.mode.index)
        assertEquals(WfdAudio.NONE, d.audio)
        // The user asked for baseline.
        assertEquals(VideoFormats.PROFILE_CBP, WfdChooser.choose(RtspMessage.parseParams(LUX_M3), WfdPrefs(allowHigh = false)).profile)
    }
}

class RtspTest {
    @Test fun readerSplitsMessagesAndBodies() {
        val text = "OPTIONS * RTSP/1.0\r\nCSeq: 1\r\nRequire: org.wfa.wfd1.0\r\n\r\n" +
            "RTSP/1.0 200 OK\r\nCSeq: 2\r\nContent-Type: text/parameters\r\nContent-Length: ${LUX_M3.length}\r\n\r\n$LUX_M3" +
            "SET_PARAMETER rtsp://localhost/wfd1.0 RTSP/1.0\r\nCSeq: 3\r\nContent-Length: 17\r\n\r\nwfd_idr_request\r\n"
        val r = RtspReader(ByteArrayInputStream(text.toByteArray()))
        val a = r.next()!!; val b = r.next()!!; val c = r.next()!!
        assertEquals("OPTIONS", a.method); assertEquals(1, a.cseq)
        assertTrue(b.isReply); assertEquals(200, b.status); assertEquals("RTP/AVP/UDP;unicast 1028 0 mode=play", b.params()["wfd_client_rtp_ports"])
        assertEquals("SET_PARAMETER", c.method); assertTrue(c.body.contains("wfd_idr_request"))
        assertEquals(null, r.next())
    }

    @Test fun miceSourceReadyMatchesTheLaptopSender() {
        // tools/wfd_source.py: size, version 1, command 1, name (UTF-16LE), port, 16-byte id.
        val id = "luxmiracast-test".toByteArray()
        val m = MiceClient.sourceReady("ab", 7236, id)
        val want = byteArrayOf(0, 35, 1, 1, 0, 0, 4, 'a'.code.toByte(), 0, 'b'.code.toByte(), 0, 2, 0, 2, 0x1c, 0x44, 3, 0, 16) + id
        assertContentEquals(want, m)
        assertContentEquals(byteArrayOf(0, 4, 1, 2), MiceClient.stopProjection())
        val withIp = MiceClient.sourceReady("ab", 7236, id, "192.168.1.5")
        assertEquals(withIp.size, ((withIp[0].toInt() and 255) shl 8) or (withIp[1].toInt() and 255))
        assertEquals(MiceClient.TLV_LUX_SOURCE_IPV4, withIp[want.size].toInt() and 255)
    }
}

/**
 * A sink that behaves like luxmiracast (luxmiracast.c: MICE accept, RTSP client M1-M7, IDR
 * request, TEARDOWN) and demuxes the RTP it receives, on the loopback interface.
 */
class FakeSink(val idrAfterFrames: Int = 30) : AutoCloseable {
    val mice = ServerSocket(0, 5, InetAddress.getLoopbackAddress())
    val udp = DatagramSocket(0, InetAddress.getLoopbackAddress())
    val demux = TsMuxerTest.SinkLikeDemux()
    val playing = CountDownLatch(1)
    val ended = CountDownLatch(1)
    val idrSent = AtomicInteger()
    @Volatile var sourceName = ""
    @Volatile var chosenVideo = ""
    @Volatile var rtpPackets = 0
    private var cseq = 1

    fun start() {
        Thread {
            val m = mice.accept()
            val inp = m.getInputStream()
            val hdr = ByteArray(4)
            inp.readNBytes(hdr, 0, 4)
            val len = ((hdr[0].toInt() and 255) shl 8) or (hdr[1].toInt() and 255)
            val body = inp.readNBytes(len - 4)
            var i = 0; var port = 7236
            while (i + 3 <= body.size) {
                val t = body[i].toInt() and 255; val l = ((body[i + 1].toInt() and 255) shl 8) or (body[i + 2].toInt() and 255)
                if (t == 0) sourceName = String(body, i + 3, l, Charsets.UTF_16LE)
                if (t == 2) port = ((body[i + 3].toInt() and 255) shl 8) or (body[i + 4].toInt() and 255)
                i += 3 + l
            }
            rtsp(Socket(InetAddress.getLoopbackAddress(), port))
            m.close()
        }.apply { isDaemon = true; start() }
        Thread {
            val buf = ByteArray(2000)
            try {
                while (true) {
                    val p = DatagramPacket(buf, buf.size)
                    udp.receive(p)
                    rtpPackets++
                    var o = 12
                    while (o + 188 <= p.length) { demux.packet(p.data.copyOfRange(o, o + 188)); o += 188 }
                }
            } catch (_: Exception) { }
        }.apply { isDaemon = true; start() }
    }

    private fun rtsp(s: Socket) {
        val out = s.getOutputStream()
        val r = RtspReader(s.getInputStream())
        fun send(m: RtspMessage) = synchronized(out) { out.write(m.toString().toByteArray()); out.flush() }
        var session = ""
        var url = ""
        var setupC = -1; var playC = -1
        while (true) {
            val m = r.next() ?: break
            if (m.isReply) {
                if (m.cseq == setupC) { session = m.header("Session")!!.substringBefore(';'); playC = cseq++; send(RtspMessage.request("PLAY", url, playC, listOf("Session" to session))) }
                else if (m.cseq == playC) {
                    playing.countDown()
                    if (idrAfterFrames >= 0) Thread {
                        Thread.sleep(150)
                        idrSent.incrementAndGet()
                        send(RtspMessage.request("SET_PARAMETER", url, cseq++, listOf("Session" to session), "wfd_idr_request\r\n"))
                    }.start()
                }
                continue
            }
            when (m.method) {
                "OPTIONS" -> { send(RtspMessage.reply(m.cseq, listOf("Public" to "org.wfa.wfd1.0, SET_PARAMETER, GET_PARAMETER"))); send(RtspMessage.request("OPTIONS", "*", cseq++, listOf("Require" to "org.wfa.wfd1.0"))) }
                "GET_PARAMETER" -> send(RtspMessage.reply(m.cseq, body = if (m.body.isEmpty()) "" else LUX_M3))
                "SET_PARAMETER" -> {
                    send(RtspMessage.reply(m.cseq))
                    val p = m.params()
                    p["wfd_presentation_URL"]?.let { url = it.substringBefore(' ') }
                    p["wfd_video_formats"]?.let { chosenVideo = it }
                    when (p["wfd_trigger_method"]) {
                        "SETUP" -> { setupC = cseq++; send(RtspMessage.request("SETUP", url, setupC, listOf("Transport" to "RTP/AVP/UDP;unicast;client_port=${udp.localPort}-${udp.localPort + 1}"))) }
                        "TEARDOWN" -> { send(RtspMessage.request("TEARDOWN", url, cseq++, listOf("Session" to session))); Thread.sleep(50); s.close(); ended.countDown(); return }
                    }
                }
            }
        }
        ended.countDown()
    }

    /** The IDR request is sent from the RTSP thread on its next message; nudge it with a keep-alive. */
    override fun close() { mice.close(); udp.close() }
}

class MiracastSenderTest {
    @Test fun wholeSessionOnLoopback() {
        val sink = FakeSink(idrAfterFrames = 0).apply { start() }
        val started = CountDownLatch(1)
        val idr = AtomicInteger()
        var choice: WfdChoice? = null
        val s = MiracastSender(MiracastSender.Config("127.0.0.1", "Phone ü", WfdPrefs(), rtspPort = 0, micePort = sink.mice.localPort,
            bindAddress = InetAddress.getLoopbackAddress()), object : MiracastSender.Events {
            override fun onStartMedia(choice: WfdChoice) { choiceSet(choice); started.countDown() }
            fun choiceSet(c: WfdChoice) { choice = c }
            override fun onIdrRequest() { idr.incrementAndGet() }
            override fun onEnd(reason: String) {}
        })
        s.start()
        assertTrue(started.await(10, TimeUnit.SECONDS), "PLAY")
        assertTrue(sink.playing.await(1, TimeUnit.SECONDS))
        assertEquals("Phone ü", sink.sourceName)
        assertEquals(6, choice!!.mode.index)
        assertTrue(sink.chosenVideo.startsWith("00 00 02 02 00000040"))
        val r = Random(5)
        val sent = ArrayList<ByteArray>()
        for (i in 0 until 120) {
            val au = ByteArray(if (i % 60 == 0) 90_000 else 9_000 + r.nextInt(4000)) { 1 }
            au[3] = 1; au[0] = 0; au[1] = 0; au[2] = 0; au[4] = if (i % 60 == 0) 0x65 else 0x41
            sent.add(au)
            s.sendVideo(au, org.luxmips.link.util.nowUs(), i % 60 == 0)
            if (i % 2 == 0) s.sendAudio(ByteArray(300) { 7 }, org.luxmips.link.util.nowUs())
        }
        Thread.sleep(300)
        assertEquals(1, idr.get(), "the sink's wfd_idr_request reached the encoder side")
        s.stop()
        assertTrue(sink.ended.await(5, TimeUnit.SECONDS), "TEARDOWN")
        Thread.sleep(100)
        assertEquals(120, sink.demux.frames.size)
        for (i in sent.indices) assertContentEquals(sent[i], H264.stripAud(sink.demux.frames[i]))
        assertEquals(60, sink.demux.audio.size)
        assertEquals(0, sink.demux.ccErrors)
        assertEquals(120L, s.stats().videoFrames)
        sink.close()
    }
}
