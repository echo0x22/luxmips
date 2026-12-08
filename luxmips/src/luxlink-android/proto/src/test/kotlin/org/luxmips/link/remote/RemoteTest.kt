// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.remote

import org.luxmips.link.util.hex
import org.luxmips.link.util.unhex
import java.io.InputStream
import java.net.InetAddress
import java.net.ServerSocket
import java.net.Socket
import java.security.MessageDigest
import java.util.Base64
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

/**
 * A server that checks what luxremote.c checks (ws_text): the auth line's shape and HMAC, the
 * command MAC (64 bits of HMAC(session key, "SEQ COMMAND")) and strictly increasing SEQ.
 */
class FakeLuxRemote(private val token: String) : AutoCloseable {
    val ss = ServerSocket(0, 5, InetAddress.getLoopbackAddress())
    val commands = LinkedBlockingQueue<String>()
    val rejected = LinkedBlockingQueue<String>()
    @Volatile var rotateTo: String? = null

    fun start() = Thread { while (true) { val s = try { ss.accept() } catch (e: Exception) { return@Thread }; Thread { serve(s) }.start() } }.apply { isDaemon = true; start() }

    private fun readFrame(i: InputStream): String? {
        val h0 = i.read(); if (h0 < 0) return null
        val h1 = i.read()
        var n = h1 and 127
        if (n == 126) n = (i.read() shl 8) or i.read()
        val mask = i.readNBytes(4)
        val d = i.readNBytes(n)
        for (k in d.indices) d[k] = (d[k].toInt() xor mask[k and 3].toInt()).toByte()
        if (h0 and 15 == 8) return null
        return String(d)
    }

    private fun send(s: Socket, t: String) {
        val b = t.toByteArray()
        val h = if (b.size < 126) byteArrayOf(0x81.toByte(), b.size.toByte()) else byteArrayOf(0x81.toByte(), 126, (b.size shr 8).toByte(), b.size.toByte())
        s.getOutputStream().write(h + b)
    }

    private fun serve(s: Socket) {
        val i = s.getInputStream()
        val head = StringBuilder()
        while (!head.endsWith("\r\n\r\n")) head.append(i.read().toChar())
        val key = head.lines().first { it.startsWith("Sec-WebSocket-Key:") }.substringAfter(':').trim()
        val acc = Base64.getEncoder().encodeToString(MessageDigest.getInstance("SHA-1").digest((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").toByteArray()))
        s.getOutputStream().write("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: $acc\r\n\r\n".toByteArray())
        val sn = "0123456789abcdef0123456789abcdef"
        send(s, """{"t":"hello","n":"$sn","v":1}""")
        val auth = readFrame(i) ?: return
        val tok = token.toByteArray()
        val parts = auth.split(' ')
        if (parts.size != 3 || parts[1].length != 32 || parts[2].length != 64 ||
            parts[2] != Hmac.sha256(tok, "auth:$sn:${parts[1]}").hex()) { send(s, """{"t":"denied"}"""); s.close(); return }
        val cn = parts[1]
        val proof = Hmac.sha256(tok, "srv:$sn:$cn").hex().substring(0, 32)
        val k = Hmac.sha256(tok, "sess:$sn:$cn")
        send(s, """{"t":"ok","proof":"$proof","host":"luxmips","mdns":"luxmips.local","ip":"127.0.0.1","port":${ss.localPort}}""")
        send(s, """{"t":"state","vol":12,"muted":0,"volmax":30,"screen":"","front":{"state":"menu","name":"","pid":0},"np":null}""")
        var last = 0L
        while (true) {
            val f = readFrame(i) ?: break
            val sp1 = f.indexOf(' '); val sp2 = f.indexOf(' ', sp1 + 1)
            val seq = f.substring(0, sp1).toLong()
            val mac = f.substring(sp1 + 1, sp2)
            val cmd = f.substring(sp2 + 1)
            val want = Hmac.sha256(k, "$seq $cmd").hex(0, 8)
            if (seq <= last || mac != want) { rejected.add(f); continue }
            last = seq
            commands.add(cmd)
            when {
                cmd == "apps" -> send(s, """{"t":"apps","apps":[{"f":"doom2.app","name":"DOOM II","name_ru":"","comment":"","comment_ru":"","cat":"Games","icon":"flame","ok":1,"remote":1}]}""")
                cmd.startsWith("open ") -> {
                    val u = cmd.removePrefix("open ")
                    if (u.startsWith("https://") || u.startsWith("http://")) send(s, """{"t":"opened","target":"browser","url":"$u"}""")
                    else send(s, """{"t":"error","text":"Only http:// and https:// links can be opened."}""")
                }
                cmd.startsWith("p ") -> send(s, """{"t":"pong","n":${cmd.substring(2)}}""")
                cmd == "rotate" -> {
                    val nt = rotateTo!!
                    val pad = Hmac.sha256(k, "rotate")
                    val enc = ByteArray(22) { (nt[it].code xor pad[it].toInt()).toByte() }
                    send(s, """{"t":"rotated","enc":"${enc.hex()}"}""")
                }
            }
        }
    }

    override fun close() = ss.close()
}

class RemoteTest {
    private val token = "AbCdEfGhIjKlMnOpQrStUv"

    @Test fun pairingUrl() {
        val p = PairingUrl.parse("http://luxmips.local:8320/#t=$token")!!
        assertEquals("luxmips.local", p.host); assertEquals(8320, p.port); assertEquals(token, p.token)
        assertEquals(8320, PairingUrl.parse("10.20.90.4#t=$token")!!.port)
        assertEquals(null, PairingUrl.parse("http://luxmips.local:8320/"))
        assertEquals(null, PairingUrl.parse("http://x/#t=short"))
    }

    @Test fun pairsAndSignsEveryCommand() {
        val srv = FakeLuxRemote(token).apply { start() }
        val states = LinkedBlockingQueue<RemoteState>()
        val apps = CountDownLatch(1)
        val rotated = LinkedBlockingQueue<String>()
        val c = LuxRemoteClient("127.0.0.1", srv.ss.localPort, token, object : LuxRemoteClient.Listener {
            override fun onState(state: RemoteState) { states.add(state) }
            override fun onApps(list: List<RemoteApp>) { if (list.single().id == "doom2.app") apps.countDown() }
            override fun onTokenRotated(newToken: String) { rotated.add(newToken) }
        })
        c.connect()
        assertEquals(12, states.poll(2, TimeUnit.SECONDS)!!.vol)
        assertTrue(apps.await(2, TimeUnit.SECONDS))
        assertEquals("apps", srv.commands.poll(2, TimeUnit.SECONDS))
        assertTrue(srv.commands.poll(2, TimeUnit.SECONDS)!!.startsWith("p "))
        c.keyDown(Dev.REMOTE, Keys.OK)
        assertEquals("k r 352 1", srv.commands.poll(2, TimeUnit.SECONDS))
        // Held: heartbeats every 400 ms keep it down on the server.
        assertEquals("h", srv.commands.poll(1, TimeUnit.SECONDS))
        c.keyUp(Dev.REMOTE, Keys.OK)
        var x = srv.commands.poll(1, TimeUnit.SECONDS)
        while (x == "h") x = srv.commands.poll(1, TimeUnit.SECONDS)
        assertEquals("k r 352 0", x)
        c.text("ls -la\n"); assertEquals("t ls -la\n", srv.commands.poll(1, TimeUnit.SECONDS))
        c.laser(20000, -5); assertEquals("laser 10000 0", srv.commands.poll(1, TimeUnit.SECONDS))
        c.volumeStep(-1); assertEquals("vol -1", srv.commands.poll(1, TimeUnit.SECONDS))
        c.combo(listOf(Keys.CTRL), 46)
        assertEquals(listOf("k k 29 1", "tap k 46", "k k 29 0"), List(3) { srv.commands.poll(1, TimeUnit.SECONDS) })
        val opened = c.openUrlAwait("https://en.wikipedia.org/wiki/Projector")
        assertEquals("opened", opened["t"])
        assertEquals("open https://en.wikipedia.org/wiki/Projector", srv.commands.poll(1, TimeUnit.SECONDS))
        assertFailsWith<java.io.IOException> { c.openUrlAwait("javascript:alert(1)") }
        srv.rotateTo = "ZyXwVuTsRqPoNmLkJiHgFe"
        c.unpairOthers()
        assertEquals("ZyXwVuTsRqPoNmLkJiHgFe", rotated.poll(2, TimeUnit.SECONDS))
        assertTrue(srv.rejected.isEmpty(), "every MAC and sequence number was accepted: ${srv.rejected}")
        c.close(); srv.close()
    }

    @Test fun wrongTokenIsDenied() {
        val srv = FakeLuxRemote(token).apply { start() }
        val c = LuxRemoteClient("127.0.0.1", srv.ss.localPort, "WrongWrongWrongWrong00", object : LuxRemoteClient.Listener {})
        assertFailsWith<LuxRemoteClient.Denied> { c.connect() }
        srv.close()
    }

    @Test fun liveTyping() {
        val out = ArrayList<String>()
        val t = LiveTyper(object : LiveTyper.Output {
            override fun tap(code: Int) { out.add("tap $code") }
            override fun text(s: String) { out.add("t $s") }
        })
        t.sync("hel"); t.sync("hello")
        assertEquals(listOf("t hel", "t lo"), out); out.clear()
        t.sync("hell")                                      // backspace at the end
        assertEquals(listOf("t \b"), out); out.clear()
        t.sync("hXell")                                     // an insertion in the middle: ← × 3, X, → × 3
        assertEquals(listOf("tap 105", "tap 105", "tap 105", "t X", "tap 106", "tap 106", "tap 106"), out); out.clear()
        t.sync("hXell привет")                               // Cyrillic is not typed, the space is
        assertEquals(listOf("t  "), out)
        assertEquals("привет", t.untyped.toString())
    }

    @Test fun jsonRoundTrip() {
        val m = org.luxmips.link.util.Json.obj("""{"t":"state","vol":12,"np":null,"a":[1,"x\né",true],"o":{"k":-1.5e2}}""")
        assertEquals("state", m["t"]); assertEquals(12.0, m["vol"]); assertEquals(null, m["np"])
        assertEquals(listOf(1.0, "x\né", true), m["a"])
        assertEquals("""{"a":[1,"q\"",null]}""", org.luxmips.link.util.Json.write(mapOf("a" to listOf(1, "q\"", null))))
        assertNotNull(unhex("00ff"))
    }
}
