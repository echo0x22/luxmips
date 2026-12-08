// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.discovery

import org.luxmips.link.util.ByteWriter
import org.luxmips.link.util.be16
import org.luxmips.link.util.be32
import org.luxmips.link.util.u8
import java.io.IOException
import java.net.InetAddress

/** DNS messages as mDNS uses them (RFC 1035 with RFC 6762's unicast-response bit). */
object Dns {
    const val A = 1
    const val PTR = 12
    const val TXT = 16
    const val AAAA = 28
    const val SRV = 33
    const val ANY = 255

    data class Question(val name: String, val type: Int, val unicastResponse: Boolean = false)

    sealed class Record(open val name: String, open val ttl: Int) {
        data class Ptr(override val name: String, override val ttl: Int, val target: String) : Record(name, ttl)
        data class Srv(override val name: String, override val ttl: Int, val priority: Int, val weight: Int, val port: Int, val target: String) : Record(name, ttl)
        data class Txt(override val name: String, override val ttl: Int, val entries: Map<String, String>) : Record(name, ttl)
        data class Addr(override val name: String, override val ttl: Int, val address: InetAddress) : Record(name, ttl)
        data class Other(override val name: String, override val ttl: Int, val type: Int) : Record(name, ttl)
    }

    data class Message(val id: Int, val response: Boolean, val questions: List<Question>, val records: List<Record>)

    fun query(questions: List<Question>, id: Int = 0): ByteArray {
        val w = ByteWriter(64)
        w.be16(id).be16(0).be16(questions.size).be16(0).be16(0).be16(0)
        for (q in questions) {
            name(w, q.name)
            w.be16(q.type).be16(if (q.unicastResponse) 0x8001 else 1)
        }
        return w.toByteArray()
    }

    private fun name(w: ByteWriter, n: String) {
        for (label in n.trimEnd('.').split('.')) {
            val b = label.toByteArray(Charsets.UTF_8)
            require(b.size in 1..63) { "bad DNS label '$label'" }
            w.u8(b.size).bytes(b)
        }
        w.u8(0)
    }

    fun parse(b: ByteArray, len: Int = b.size): Message {
        if (len < 12) throw IOException("short DNS message")
        val p = Parser(b, len)
        val id = b.be16(0)
        val flags = b.be16(2)
        val qd = b.be16(4)
        val n = b.be16(6) + b.be16(8) + b.be16(10)
        p.i = 12
        val qs = ArrayList<Question>()
        repeat(qd) {
            val nm = p.name()
            val t = p.u16(); val c = p.u16()
            qs.add(Question(nm, t, c and 0x8000 != 0))
        }
        val rs = ArrayList<Record>()
        repeat(n) {
            val nm = p.name()
            val type = p.u16(); p.u16()
            val ttl = p.u32()
            val rdlen = p.u16()
            val start = p.i
            if (start + rdlen > len) throw IOException("truncated record")
            rs.add(when (type) {
                PTR -> Record.Ptr(nm, ttl, p.name())
                SRV -> Record.Srv(nm, ttl, p.u16(), p.u16(), p.u16(), p.name())
                TXT -> {
                    val m = LinkedHashMap<String, String>()
                    while (p.i < start + rdlen) {
                        val l = b.u8(p.i); p.i++
                        val s = String(b, p.i, minOf(l, start + rdlen - p.i), Charsets.UTF_8); p.i += l
                        if (s.isNotEmpty()) m[s.substringBefore('=')] = s.substringAfter('=', "")
                    }
                    Record.Txt(nm, ttl, m)
                }
                A -> Record.Addr(nm, ttl, InetAddress.getByAddress(b.copyOfRange(start, start + 4)))
                AAAA -> Record.Addr(nm, ttl, InetAddress.getByAddress(b.copyOfRange(start, start + 16)))
                else -> Record.Other(nm, ttl, type)
            })
            p.i = start + rdlen
        }
        return Message(id, flags and 0x8000 != 0, qs, rs)
    }

    private class Parser(val b: ByteArray, val len: Int) {
        var i = 0
        fun u16(): Int { if (i + 2 > len) throw IOException("truncated"); return b.be16(i).also { i += 2 } }
        fun u32(): Int { if (i + 4 > len) throw IOException("truncated"); return b.be32(i).also { i += 4 } }
        fun name(): String {
            val sb = StringBuilder()
            var j = i
            var jumped = false
            var hops = 0
            while (true) {
                if (j >= len) throw IOException("bad name")
                val l = b.u8(j)
                if (l == 0) { j++; break }
                if (l and 0xC0 == 0xC0) {
                    if (j + 1 >= len || ++hops > 16) throw IOException("bad pointer")
                    val target = ((l and 0x3F) shl 8) or b.u8(j + 1)
                    if (!jumped) i = j + 2
                    jumped = true
                    j = target
                    continue
                }
                if (j + 1 + l > len) throw IOException("bad label")
                if (sb.isNotEmpty()) sb.append('.')
                sb.append(String(b, j + 1, l, Charsets.UTF_8))
                j += 1 + l
            }
            if (!jumped) i = j
            return sb.toString()
        }
    }
}
