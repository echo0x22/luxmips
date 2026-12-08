// SPDX-License-Identifier: GPL-2.0-only
// The client of the projector's luxremote: key codes, the pairing URL and HMAC login, state and app
// messages, and LuxRemoteClient over a WebSocket.
package org.luxmips.link.remote

import org.luxmips.link.util.Json
import org.luxmips.link.util.Log
import org.luxmips.link.util.hex
import org.luxmips.link.util.int
import org.luxmips.link.util.list
import org.luxmips.link.util.objOrNull
import org.luxmips.link.util.str
import org.luxmips.link.util.unhex
import java.io.Closeable
import java.io.IOException
import java.net.URI
import java.security.MessageDigest
import java.security.SecureRandom
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicLong
import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec

/** Linux input codes the projector understands (the IR remote's rc-vf320 map, a PC keyboard, a mouse). */
object Keys {
    const val UP = 103; const val DOWN = 108; const val LEFT = 105; const val RIGHT = 106
    const val OK = 352; const val BACK = 174; const val MENU = 139; const val HOME = 102
    const val PLAY = 207; const val SOURCE = 227; const val SETTINGS = 141; const val POWER = 116
    const val VOLDOWN = 114; const val VOLUP = 115; const val MUTE = 113
    const val ENTER = 28; const val BACKSPACE = 14; const val TAB = 15; const val ESC = 1; const val SPACE = 57
    const val K_HOME = 102; const val K_END = 107; const val K_LEFT = 105; const val K_RIGHT = 106
    const val K_UP = 103; const val K_DOWN = 108
    const val CTRL = 29; const val SHIFT = 42; const val ALT = 56; const val META = 125
    const val BTN_LEFT = 272; const val BTN_RIGHT = 273; const val BTN_MIDDLE = 274

    /** US layout codes for typing one character with modifiers (the server does this for "t"). */
    val US: Map<Char, Int> = buildMap {
        "qwertyuiop".forEachIndexed { i, c -> put(c, 16 + i) }
        "asdfghjkl".forEachIndexed { i, c -> put(c, 30 + i) }
        "zxcvbnm".forEachIndexed { i, c -> put(c, 44 + i) }
        "1234567890".forEachIndexed { i, c -> put(c, 2 + i) }
        put('-', 12); put('=', 13); put('[', 26); put(']', 27); put(';', 39); put('\'', 40); put('`', 41)
        put('\\', 43); put(',', 51); put('.', 52); put('/', 53); put(' ', 57); put('\n', 28); put('\t', 15)
    }
}

/** Devices of the projector's uinput: r = remote, k = keyboard, m = mouse/touchpad. */
enum class Dev(val c: Char) { REMOTE('r'), KEYBOARD('k'), MOUSE('m') }

/** Where to find a projector's remote and the secret that pairs with it (from the wall's QR code). */
data class PairingUrl(val host: String, val port: Int, val token: String) {
    val url get() = "http://${if (host.contains(':')) "[$host]" else host}:$port/#t=$token"

    companion object {
        const val DEFAULT_PORT = 8320
        private val TOKEN = Regex("[A-Za-z0-9_-]{22}")

        /** http://luxmips.local:8320/#t=TOKEN (the QR), or host:port#t=TOKEN; null if no token. */
        fun parse(text: String): PairingUrl? {
            val s = text.trim()
            val tok = Regex("[#&?]t=([A-Za-z0-9_-]{22})").find(s)?.groupValues?.get(1) ?: return null
            if (!TOKEN.matches(tok)) return null
            val withScheme = if (s.contains("://")) s else "http://$s"
            return try {
                val u = URI(withScheme.substringBefore('#'))
                val host = u.host ?: return null
                PairingUrl(host, if (u.port > 0) u.port else DEFAULT_PORT, tok)
            } catch (e: Exception) { null }
        }
    }
}

data class NowPlaying(val file: String, val durS: Int, val posMs: Int, val paused: Boolean, val ours: Boolean)
data class RemoteState(
    val vol: Int, val muted: Boolean, val volMax: Int, val screen: String,
    val frontState: String, val frontName: String, val np: NowPlaying?,
) {
    companion object {
        fun from(m: Map<String, Any?>): RemoteState {
            val f = m.objOrNull("front") ?: emptyMap()
            val np = m.objOrNull("np")?.let { NowPlaying(it.str("file"), it.int("dur"), it.int("pos"), it.int("paused") != 0, it.int("ours") != 0) }
            return RemoteState(m.int("vol"), m.int("muted") != 0, m.int("volmax", 30), m.str("screen"), f.str("state"), f.str("name"), np)
        }
    }
}
data class RemoteApp(
    val id: String, val name: String, val nameRu: String, val comment: String, val commentRu: String,
    val category: String, val icon: String, val ok: Boolean, val remote: Boolean,
    /** Names and descriptions per language from newer projectors: LuxMenu code ([LuxLang]) -> text. */
    val names: Map<String, String> = emptyMap(), val comments: Map<String, String> = emptyMap(),
) {
    /** The name in LuxMenu language [lang] when the projector has one, else English. */
    fun nameFor(lang: String?) = LuxLang.pick(lang, names, nameRu, name)
    fun commentFor(lang: String?) = LuxLang.pick(lang, comments, commentRu, comment)

    companion object {
        fun from(m: Map<String, Any?>) = RemoteApp(m.str("f"), m.str("name"), m.str("name_ru"), m.str("comment"), m.str("comment_ru"),
            m.str("cat"), m.str("icon"), m.int("ok") != 0, m.int("remote") != 0, m.texts("names"), m.texts("comments"))

        private fun Map<String, Any?>.texts(k: String): Map<String, String> =
            objOrNull(k)?.mapNotNull { (code, v) -> (v as? String)?.takeIf { it.isNotBlank() }?.let { code to it } }?.toMap() ?: emptyMap()
    }
}
data class PairInfo(val host: String, val mdns: String, val ip: String, val port: Int)

object Hmac {
    fun sha256(key: ByteArray, msg: ByteArray): ByteArray =
        Mac.getInstance("HmacSHA256").apply { init(SecretKeySpec(key, "HmacSHA256")) }.doFinal(msg)
    fun sha256(key: ByteArray, msg: String) = sha256(key, msg.toByteArray(Charsets.UTF_8))
    fun digest(b: ByteArray): ByteArray = MessageDigest.getInstance("SHA-256").digest(b)
}

/**
 * The LuxRemote session (luxremote README, "Security"): WebSocket /ws, the server's nonce, our
 * nonce and HMAC(token, "auth:SN:CN"), the server's proof HMAC(token, "srv:SN:CN"), then the session
 * key HMAC(token, "sess:SN:CN"). Every command is "SEQ MAC COMMAND" with MAC = HMAC(key, "SEQ COMMAND")
 * cut to 64 bits and SEQ strictly increasing. The token itself never crosses the network.
 *
 * Keys are pressed and released as the finger does; while any is held a heartbeat goes out every
 * 400 ms (the server lets a key go 1.5 s after the last one). A ping every 5 s measures the round
 * trip and notices a projector that vanished (nothing back for 14 s: closed).
 */
class LuxRemoteClient(
    val host: String,
    val port: Int,
    @Volatile var token: String,
    private val listener: Listener,
) : Closeable {
    interface Listener {
        fun onPaired(info: PairInfo) {}
        fun onState(state: RemoteState) {}
        fun onApps(apps: List<RemoteApp>) {}
        fun onRtt(ms: Int) {}
        /** info, error, untyped, laser, shown, codeshown, codebusy, ticket, uploaded: the raw message. */
        fun onMessage(type: String, m: Map<String, Any?>) {}
        fun onTokenRotated(newToken: String) {}
        /** [unpaired]: the token is no longer valid (denied, or rotated by another phone). */
        fun onClosed(reason: String, unpaired: Boolean) {}
    }

    class Denied : IOException("the projector refused this pairing code")

    companion object {
        private const val TAG = "LuxRemote"
        private val rnd = SecureRandom()
    }

    private var ws: WebSocket? = null
    private var key: ByteArray? = null
    private val seq = AtomicLong(0)
    private val closed = AtomicBoolean()
    private val held = LinkedHashSet<String>()
    @Volatile var paired = false; private set
    @Volatile var rttMs = -1; private set
    @Volatile var state: RemoteState? = null; private set
    @Volatile var apps: List<RemoteApp> = emptyList(); private set
    @Volatile var info: PairInfo? = null; private set
    @Volatile private var pingSentAt = 0L
    private val tickets = java.util.concurrent.LinkedBlockingQueue<Map<String, Any?>>()
    private val openReplies = java.util.concurrent.LinkedBlockingQueue<Map<String, Any?>>()
    private var timer: Thread? = null

    /** Connect and pair (blocking, up to [timeoutMs]); then messages arrive on [Listener] from a reader thread. */
    fun connect(timeoutMs: Int = 6000) {
        val w = WebSocket.connect(host, port, timeoutMs = timeoutMs)
        ws = w
        try {
            w.readTimeoutMs = timeoutMs
            val hello = nextJson(w, "hello")
            val sn = hello.str("n")
            val cn = ByteArray(16).also { rnd.nextBytes(it) }.hex()
            val tok = token.toByteArray(Charsets.UTF_8)
            w.sendText("auth $cn " + Hmac.sha256(tok, "auth:$sn:$cn").hex())
            val ok = nextJson(w, "ok", "denied")
            if (ok.str("t") == "denied") throw Denied()
            val proof = Hmac.sha256(tok, "srv:$sn:$cn").hex().substring(0, 32)
            if (ok.str("proof") != proof) throw IOException("the projector's proof is wrong (an impostor?)")
            key = Hmac.sha256(tok, "sess:$sn:$cn")
            info = PairInfo(ok.str("host"), ok.str("mdns"), ok.str("ip"), ok.int("port", port))
            paired = true
            w.readTimeoutMs = 0
        } catch (e: IOException) {
            w.close()
            throw e
        }
        listener.onPaired(info!!)
        Thread(::readLoop, "luxremote-rx").apply { isDaemon = true; start() }
        timer = Thread(::timerLoop, "luxremote-timer").apply { isDaemon = true; start() }
        cmd("apps")
        ping()
    }

    private fun nextJson(w: WebSocket, vararg types: String): Map<String, Any?> {
        while (true) {
            when (val f = w.read()) {
                is WebSocket.Frame.Text -> {
                    val m = try { Json.obj(f.text) } catch (e: Json.ParseError) { continue }
                    if (m.str("t") in types) return m
                }
                WebSocket.Frame.Close -> throw IOException("closed by the projector")
                else -> {}
            }
        }
    }

    private fun readLoop() {
        var reason = "closed"
        var unpaired = false
        try {
            val w = ws ?: return
            while (!closed.get()) {
                val f = w.read()
                if (f === WebSocket.Frame.Close) { reason = "closed by the projector"; break }
                if (f !is WebSocket.Frame.Text) continue
                val m = try { Json.obj(f.text) } catch (e: Json.ParseError) { continue }
                pingSentAt = 0
                when (val t = m.str("t")) {
                    "state" -> RemoteState.from(m).also { state = it; listener.onState(it) }
                    "apps" -> m.list("apps").mapNotNull { a ->
                        @Suppress("UNCHECKED_CAST") (a as? Map<String, Any?>)?.let { RemoteApp.from(it) }
                    }.also { apps = it; listener.onApps(it) }
                    "pong" -> {
                        val sent = m.str("n").toLongOrNull() ?: 0
                        rttMs = (System.nanoTime() / 1_000_000 - sent).toInt().coerceAtLeast(0)
                        listener.onRtt(rttMs)
                    }
                    "rotated" -> {
                        val k = key ?: continue
                        val pad = Hmac.sha256(k, "rotate")
                        val enc = unhex(m.str("enc"))
                        val tok = String(ByteArray(enc.size) { (enc[it].toInt() xor pad[it].toInt()).toByte() }, Charsets.ISO_8859_1)
                        if (Regex("[A-Za-z0-9_-]{22}").matches(tok)) { token = tok; listener.onTokenRotated(tok) }
                    }
                    "unpaired", "denied" -> { reason = "unpaired"; unpaired = true; break }
                    "ticket" -> { tickets.offer(m); listener.onMessage(t, m) }
                    "opened" -> { openReplies.offer(m); listener.onMessage(t, m) }
                    "error" -> { tickets.offer(m); openReplies.offer(m); listener.onMessage(t, m) }
                    else -> listener.onMessage(t, m)
                }
            }
        } catch (e: IOException) {
            if (!closed.get()) reason = "connection lost: ${e.message}"
        }
        shut(reason, unpaired)
    }

    private fun timerLoop() {
        var lastPing = System.currentTimeMillis()
        var lastBeat = 0L
        try {
            while (!closed.get()) {
                Thread.sleep(50)
                val now = System.currentTimeMillis()
                val holding = synchronized(held) { held.isNotEmpty() }
                if (holding && now - lastBeat >= 400) { lastBeat = now; cmd("h") }
                if (pingSentAt != 0L && now - pingSentAt > 14_000) { shut("the projector stopped answering", false); return }
                if (now - lastPing >= 5000) { lastPing = now; ping() }
            }
        } catch (_: InterruptedException) { }
    }

    private fun shut(reason: String, unpaired: Boolean) {
        if (!closed.compareAndSet(false, true)) return
        paired = false
        ws?.close()
        timer?.interrupt()
        Log.i(TAG, "remote closed: $reason")
        listener.onClosed(reason, unpaired)
    }

    val isOpen get() = paired && !closed.get()

    /** Send one command; false when not connected. Thread-safe. */
    fun cmd(c: String): Boolean {
        val w = ws ?: return false
        val k = key ?: return false
        if (closed.get()) return false
        val text: String
        synchronized(seq) {                                  // keep SEQ order on the wire
            val s = seq.incrementAndGet()
            val mac = Hmac.sha256(k, "$s $c").hex(0, 8)
            text = "$s $mac $c"
            try { w.sendText(text) } catch (e: IOException) {
                Thread { shut("send failed: ${e.message}", false) }.start()
                return false
            }
        }
        return true
    }

    fun ping() {
        if (cmd("p ${System.nanoTime() / 1_000_000}") && pingSentAt == 0L) pingSentAt = System.currentTimeMillis()
    }

    // ---------------------------------------------------------------- the commands of the web remote
    fun keyDown(d: Dev, code: Int) {
        val id = "${d.c}$code"
        synchronized(held) { if (!held.add(id)) return }
        cmd("k ${d.c} $code 1")
    }
    fun keyUp(d: Dev, code: Int) {
        val id = "${d.c}$code"
        synchronized(held) { if (!held.remove(id)) return }
        cmd("k ${d.c} $code 0")
    }
    fun releaseAll() {
        val all = synchronized(held) { held.toList().also { held.clear() } }
        for (id in all) cmd("k ${id[0]} ${id.substring(1)} 0")
    }
    fun tap(d: Dev, code: Int) = cmd("tap ${d.c} $code")
    fun move(dx: Int, dy: Int) = cmd("m ${dx.coerceIn(-4000, 4000)} ${dy.coerceIn(-4000, 4000)}")
    fun wheel(v: Int, h: Int = 0) = cmd("w ${v.coerceIn(-20, 20)} ${h.coerceIn(-20, 20)}")
    /** Typed on the US layout by the server; long text goes in pieces (8 KiB frame limit). */
    fun text(s: String) { var i = 0; while (i < s.length) { cmd("t " + s.substring(i, minOf(s.length, i + 1500))); i += 1500 } }
    fun combo(mods: List<Int>, code: Int) {
        for (m in mods) cmd("k k $m 1")
        tap(Dev.KEYBOARD, code)
        for (m in mods.reversed()) cmd("k k $m 0")
    }
    fun volume(level: Int) = cmd("vol $level")
    fun volumeStep(d: Int) = cmd("vol " + (if (d >= 0) "+$d" else "$d"))
    fun mute(on: Boolean) = cmd("vol mute ${if (on) 1 else 0}")
    fun requestApps() = cmd("apps")
    fun launch(id: String) = cmd("launch $id")
    /** Open an http(s) URL in the projector's browser (LuxSurf), launching it if needed. */
    fun openUrl(url: String): Boolean {
        val u = url.trim()
        if (u.length < 10 || u.length > 2048) return false
        if (!(u.startsWith("http://", true) || u.startsWith("https://", true))) return false
        if (u.any { it.code <= 0x20 || it.code >= 0x7f }) return false
        return cmd("open $u")
    }
    /** Send authenticated "open URL" and wait for the projector's confirmation or error. */
    fun openUrlAwait(url: String, timeoutMs: Long = 10_000): Map<String, Any?> {
        openReplies.clear()
        if (!openUrl(url)) throw IOException("invalid link")
        val r = openReplies.poll(timeoutMs, java.util.concurrent.TimeUnit.MILLISECONDS)
            ?: throw IOException("no reply from the projector")
        if (r.str("t") == "error") throw IOException(r.str("text").ifEmpty { "could not open link" })
        return r
    }
    fun stopMedia() = cmd("stop")
    fun closeFront() = cmd("close")
    fun home() = cmd("home")
    fun pause() = cmd("pause")
    fun seek(seconds: Int) = cmd("seek ${seconds.coerceIn(-60, 60)}")
    fun laser(x: Int, y: Int) = cmd("laser ${x.coerceIn(0, 10000)} ${y.coerceIn(0, 10000)}")
    fun laserOff() = cmd("laser off")
    fun center() = cmd("center")
    fun requestState() = cmd("state")
    /** New token: every other phone must scan again; we get it back encrypted ([Listener.onTokenRotated]). */
    fun unpairOthers() = cmd("rotate")

    /**
     * Upload: a one-time ticket over this channel, then POST /upload?k=TICKET with exactly [size]
     * bytes. [kind] "file" (saved in /root/media, [play] starts a video) or "frame" (1280x720 RGB rows
     * shown on the wall). Returns the server's JSON answer.
     */
    fun upload(kind: String, name: String, size: Long, play: Boolean, body: java.io.InputStream,
               progress: (Long) -> Unit = {}): Map<String, Any?> {
        tickets.clear()
        if (!cmd("up $kind $size ${if (play) 1 else 0} ${name.replace(Regex("[\r\n]"), " ")}")) throw IOException("not connected")
        val t = tickets.poll(10, java.util.concurrent.TimeUnit.SECONDS) ?: throw IOException("no upload ticket")
        if (t.str("t") == "error") throw IOException(t.str("text"))
        val k = t.str("k")
        val s = java.net.Socket()
        s.connect(java.net.InetSocketAddress(host, port), 5000)
        s.use {
            val o = it.getOutputStream()
            o.write(("POST /upload?k=$k HTTP/1.1\r\nHost: $host:$port\r\nContent-Type: application/octet-stream\r\n" +
                "Content-Length: $size\r\nConnection: close\r\n\r\n").toByteArray())
            val buf = ByteArray(64 * 1024)
            var sent = 0L
            while (sent < size) {
                val r = body.read(buf, 0, minOf(buf.size.toLong(), size - sent).toInt())
                if (r < 0) throw IOException("the file ended early")
                o.write(buf, 0, r)
                sent += r
                progress(sent)
            }
            o.flush()
            val reply = it.getInputStream().readBytes().toString(Charsets.UTF_8)
            val code = reply.substringBefore("\r\n").split(' ').getOrNull(1)?.toIntOrNull() ?: 0
            if (code != 200) throw IOException("upload refused ($code)")
            return try { Json.obj(reply.substringAfter("\r\n\r\n")) } catch (e: Json.ParseError) { emptyMap() }
        }
    }

    override fun close() {
        releaseAll()
        laserOff()
        shut("closed by us", false)
    }
}
