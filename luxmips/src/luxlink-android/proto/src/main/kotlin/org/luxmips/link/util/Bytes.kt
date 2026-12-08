// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.util

/** Small byte helpers shared by every protocol in this module. All integers are big-endian. */

private val HEX = "0123456789abcdef".toCharArray()

fun ByteArray.hex(from: Int = 0, to: Int = size): String {
    val sb = StringBuilder((to - from) * 2)
    for (i in from until to) {
        val b = this[i].toInt() and 0xff
        sb.append(HEX[b ushr 4]).append(HEX[b and 15])
    }
    return sb.toString()
}

fun unhex(s: String): ByteArray {
    require(s.length % 2 == 0) { "odd hex length" }
    return ByteArray(s.length / 2) { i ->
        val hi = Character.digit(s[2 * i], 16)
        val lo = Character.digit(s[2 * i + 1], 16)
        require(hi >= 0 && lo >= 0) { "bad hex" }
        ((hi shl 4) or lo).toByte()
    }
}

fun ByteArray.u8(i: Int): Int = this[i].toInt() and 0xff
fun ByteArray.be16(i: Int): Int = (u8(i) shl 8) or u8(i + 1)
fun ByteArray.be32(i: Int): Int = (u8(i) shl 24) or (u8(i + 1) shl 16) or (u8(i + 2) shl 8) or u8(i + 3)
fun ByteArray.be64(i: Int): Long = (be32(i).toLong() shl 32) or (be32(i + 4).toLong() and 0xffffffffL)

fun ByteArray.putBe16(i: Int, v: Int) { this[i] = (v ushr 8).toByte(); this[i + 1] = v.toByte() }
fun ByteArray.putBe32(i: Int, v: Int) {
    this[i] = (v ushr 24).toByte(); this[i + 1] = (v ushr 16).toByte()
    this[i + 2] = (v ushr 8).toByte(); this[i + 3] = v.toByte()
}
fun ByteArray.putBe64(i: Int, v: Long) { putBe32(i, (v ushr 32).toInt()); putBe32(i + 4, v.toInt()) }

/** A growable output buffer, cheaper than ByteArrayOutputStream for the many small fields we write. */
class ByteWriter(initial: Int = 256) {
    var buf = ByteArray(initial)
        private set
    var size = 0
        private set

    private fun room(n: Int) {
        if (size + n > buf.size) buf = buf.copyOf(maxOf(buf.size * 2, size + n))
    }

    fun u8(v: Int): ByteWriter { room(1); buf[size++] = v.toByte(); return this }
    fun be16(v: Int): ByteWriter { room(2); buf.putBe16(size, v); size += 2; return this }
    fun be32(v: Int): ByteWriter { room(4); buf.putBe32(size, v); size += 4; return this }
    fun be64(v: Long): ByteWriter { room(8); buf.putBe64(size, v); size += 8; return this }
    fun bytes(b: ByteArray, off: Int = 0, len: Int = b.size - off): ByteWriter {
        room(len); System.arraycopy(b, off, buf, size, len); size += len; return this
    }
    fun zeros(n: Int): ByteWriter { room(n); java.util.Arrays.fill(buf, size, size + n, 0); size += n; return this }
    fun reset() { size = 0 }
    fun toByteArray(): ByteArray = buf.copyOf(size)
}

/** Read exactly [n] bytes or throw [java.io.EOFException]. */
fun java.io.InputStream.readFully(b: ByteArray, off: Int = 0, n: Int = b.size - off) {
    var got = 0
    while (got < n) {
        val r = read(b, off + got, n - got)
        if (r < 0) throw java.io.EOFException("closed after $got of $n bytes")
        got += r
    }
}
