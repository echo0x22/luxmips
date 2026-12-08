// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.hclink

import org.luxmips.link.util.be32
import org.luxmips.link.util.putBe32
import org.luxmips.link.util.readFully
import java.io.IOException
import java.io.InputStream
import java.net.URLDecoder
import java.util.Base64

/**
 * The HiChip casting protocol as stock HiChip receivers speak it (docs/hclink/PROTOCOL.md). We are
 * the sender (the phone side). Every integer is 32-bit big-endian. A packet is a 16-byte header
 * (total length = 16 + payload, sequence, type tag, check) and the payload.
 */
enum class HcType(val tag: Int) {
    UNK(0x00000000), VID(0x00444956), AUD(0x00445541), SETS(0x53544553), SETR(0x52544553), SETC(0x43544553),
    SETF(0x46544553), SETV(0x56544553), DBG(0x00474244), STOP(0x504F5453), UPG(0x00475055), UPGI(0x49475055),
    PING(0x474E4950), SINF(0x464E4953), LOCK(0x4B434F4C), PAUS(0x53554150), RESM(0x4D534552), INTE(0x45544E49);

    companion object {
        private val byTag = values().associateBy { it.tag }
        fun of(tag: Int) = byTag[tag] ?: UNK
    }
}

class HcPacket(val type: HcType, val payload: ByteArray, val seq: Int = 0, val check: Int = 0) {
    companion object {
        const val HEADER = 16
        const val MAX_IN = 1 shl 20                      // receiver packets are at most 4 KiB; be generous

        /** Header + payload in one array, so it goes out in one write() (what receivers expect). */
        fun encode(type: HcType, payload: ByteArray, seq: Int, off: Int = 0, len: Int = payload.size - off): ByteArray {
            val b = ByteArray(HEADER + len)
            b.putBe32(0, HEADER + len)
            b.putBe32(4, seq)
            b.putBe32(8, type.tag)
            b.putBe32(12, if (type == HcType.SETR) 1 else 0)
            System.arraycopy(payload, off, b, HEADER, len)
            return b
        }

        /**
         * A length-framed reader: TCP may split or join packets, so one read() is not one packet.
         * Null at end of stream.
         */
        fun read(input: InputStream): HcPacket? {
            val h = ByteArray(HEADER)
            val first = input.read()
            if (first < 0) return null
            h[0] = first.toByte()
            input.readFully(h, 1, HEADER - 1)
            val len = h.be32(0)
            if (len < HEADER || len > MAX_IN) throw IOException("bad packet length $len")
            val p = ByteArray(len - HEADER)
            input.readFully(p)
            return HcPacket(HcType.of(h.be32(8)), p, h.be32(4), h.be32(12))
        }
    }

    fun int(i: Int) = if (payload.size >= i + 4) payload.be32(i) else 0
}

/** The receiver's device record (SETV, 328 bytes; the first 304 are mandatory). */
data class HcSetv(
    val resolution: Int, val outResolution: Int, val audio: Boolean, val product: String, val version: Long,
    val upgradeUrl: String, val verticalMode: Int, val verticalAutoRevolve: Int, val fullMode: Int,
    val codec: Int, val fps: Int, val bitrate: Int,
) {
    /** Encoded size, short side x long side (PROTOCOL.md 4.2). Index 0 ("auto") is 720x1280 for us. */
    val shortLong: Pair<Int, Int> get() = when (resolution) {
        0, 2 -> 720 to 1280
        3 -> 480 to 720
        4 -> 480 to 854
        5 -> 540 to 960
        6 -> 768 to 1024
        else -> 1080 to 1920
    }
    val jpeg get() = codec == 1
    val rateControl get() = codec == 0
    val fpsOrDefault get() = if (fps <= 0) 60 else fps
    val bitrateOrDefault get() = if (bitrate <= 0) 16_000_000 else bitrate

    fun size(landscape: Boolean): Pair<Int, Int> = shortLong.let { (s, l) -> if (landscape) l to s else s to l }

    companion object {
        fun parse(p: ByteArray): HcSetv {
            if (p.size < 304) throw IOException("SETV of ${p.size} bytes (304 needed)")
            fun i(o: Int) = if (p.size >= o + 4) p.be32(o) else 0
            fun s(o: Int, n: Int): String {
                val end = (o until o + n).firstOrNull { p[it].toInt() == 0 } ?: return ""
                return String(p, o, end - o, Charsets.UTF_8).trim()
            }
            return HcSetv(i(0), i(4), i(8) == 1, s(12, 32), i(44).toLong() and 0xffffffffL, s(48, 256),
                i(304), i(308), i(312), i(316), i(320), i(324))
        }

        /** For tests and a future receiver: the 328-byte record. */
        fun encode(v: HcSetv): ByteArray {
            val p = ByteArray(328)
            p.putBe32(0, v.resolution); p.putBe32(4, v.outResolution); p.putBe32(8, if (v.audio) 1 else 0)
            v.product.toByteArray().copyInto(p, 12, 0, minOf(31, v.product.length))
            p.putBe32(44, v.version.toInt())
            v.upgradeUrl.toByteArray().let { it.copyInto(p, 48, 0, minOf(255, it.size)) }
            p.putBe32(304, v.verticalMode); p.putBe32(308, v.verticalAutoRevolve); p.putBe32(312, v.fullMode)
            p.putBe32(316, v.codec); p.putBe32(320, v.fps); p.putBe32(324, v.bitrate)
            return p
        }
    }
}

/** The four display settings (SETS); their meaning belongs to the receiver. */
data class HcSettings(val outResolution: Int = 0, val verticalMode: Int = 0, val verticalAutoRevolve: Int = 0, val fullMode: Int = 0) {
    fun encode(): ByteArray = ByteArray(16).also {
        it.putBe32(0, outResolution.takeIf { v -> v in 0..3 } ?: 0)
        it.putBe32(4, verticalMode.takeIf { v -> v in 0..3 } ?: 0)
        it.putBe32(8, verticalAutoRevolve.takeIf { v -> v in 0..1 } ?: 0)
        it.putBe32(12, fullMode.takeIf { v -> v in 0..1 } ?: 0)
    }
    companion object {
        fun parse(p: ByteArray) = if (p.size < 16) null else HcSettings(p.be32(0), p.be32(4), p.be32(8), p.be32(12))
    }
}

/** SINF: before every encoder start. orientation 1 = landscape. */
fun hcSinf(landscape: Boolean, encW: Int, encH: Int, screenW: Int, screenH: Int): ByteArray = ByteArray(20).also {
    it.putBe32(0, if (landscape) 1 else 0); it.putBe32(4, encW); it.putBe32(8, encH); it.putBe32(12, screenW); it.putBe32(16, screenH)
}

/** A receiver's announcement on 224.0.0.252:8989 (JSON with a non-empty device_name). */
data class HcAnnouncement(val deviceName: String, val serviceName: String, val serviceType: String, val servicePort: String, val host: String)

object HcDiscovery {
    const val GROUP = "224.0.0.252"
    const val PORT = 8989
    const val EXPIRE_MS = 5000L

    fun parse(text: String, host: String): HcAnnouncement? {
        val m = try { org.luxmips.link.util.Json.obj(text.trim()) } catch (e: Exception) { return null }
        fun s(k: String) = when (val v = m[k]) { null -> ""; is Double -> if (v == Math.rint(v)) v.toLong().toString() else v.toString(); else -> v.toString() }
        val name = s("device_name")
        if (name.isEmpty()) return null
        return HcAnnouncement(name, s("service_name"), s("service_type"), s("service_port"), host)
    }
}

/** What the receiver's QR code (or NFC tag) asks for: soft-AP or Wi-Fi Direct. */
data class HcQr(val ssid: String, val password: String, val name: String, val p2pMac: String, val mode: String) {
    val isP2p get() = mode == "p2p" || mode == "def"
    val isAp get() = mode == "ap"

    companion object {
        /** Any string: the part after the first '?' and before '#' is a URL query (UTF-8). */
        fun parse(content: String): HcQr? {
            val q = content.substringAfter('?', "").substringBefore('#')
            if (q.isEmpty()) return null
            val m = HashMap<String, String>()
            for (kv in q.split('&')) {
                val k = kv.substringBefore('=')
                val v = kv.substringAfter('=', "")
                m[URLDecoder.decode(k, "UTF-8")] = URLDecoder.decode(v, "UTF-8")
            }
            val mode = m["m"] ?: return null
            if (mode !in setOf("ap", "p2p", "def")) return null
            return HcQr(m["s"].orEmpty(), deobfuscate(m["p"].orEmpty()), m["n"].orEmpty(), m["a"].orEmpty(), mode)
        }

        /** PROTOCOL.md 2.6: base64 (URL-safe, else standard), drop byte 0, XOR with the last two bytes. */
        fun deobfuscate(s: String): String {
            if (s.isEmpty()) return s
            val d = try { Base64.getUrlDecoder().decode(s) } catch (e: IllegalArgumentException) {
                try { Base64.getDecoder().decode(s.replace(' ', '+')) } catch (e2: IllegalArgumentException) { return s }
            }
            val n = d.size
            if (n < 3) return s
            val k0 = d[n - 2]; val k1 = d[n - 1]
            val plain = ByteArray(n - 3) { i -> (d[i + 1].toInt() xor (if (i % 2 == 0) k0 else k1).toInt()).toByte() }
            return String(plain, Charsets.UTF_8)
        }

        fun obfuscate(pw: String, r: Byte = 0x2a, k0: Byte = 0x5c, k1: Byte = 0x13): String {
            val p = pw.toByteArray(Charsets.UTF_8)
            val d = ByteArray(p.size + 3)
            d[0] = r
            for (i in p.indices) d[i + 1] = (p[i].toInt() xor (if (i % 2 == 0) k0 else k1).toInt()).toByte()
            d[p.size + 1] = k0; d[p.size + 2] = k1
            return Base64.getUrlEncoder().withoutPadding().encodeToString(d)
        }
    }
}
