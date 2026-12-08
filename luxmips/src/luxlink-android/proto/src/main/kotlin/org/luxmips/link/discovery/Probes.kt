// SPDX-License-Identifier: GPL-2.0-only
// Finding projectors on the LAN: mDNS _display._tcp, luxremote /whoami, luxcastd LXC2, HiChip
// announcements and SSDP media renderers.
package org.luxmips.link.discovery

import org.luxmips.link.hclink.HcAnnouncement
import org.luxmips.link.hclink.HcDiscovery
import org.luxmips.link.util.Json
import org.luxmips.link.util.Log
import org.luxmips.link.util.int
import org.luxmips.link.util.str
import java.io.IOException
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.Inet4Address
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.MulticastSocket
import java.net.NetworkInterface
import java.net.Socket
import java.net.SocketTimeoutException

/** A Miracast sink found through mDNS _display._tcp (luxmiracast while its app runs, Windows-style sinks). */
data class DisplayService(val instance: String, val host: String, val port: Int, val address: InetAddress?, val txt: Map<String, String>)

/**
 * mDNS queries sent from an ephemeral port: responders answer such "legacy unicast" queries
 * straight back to that port (RFC 6762 6.7), so no multicast membership (and on Android no
 * MulticastLock) is needed to hear them.
 */
object Mdns {
    private const val TAG = "Mdns"
    val GROUP: InetAddress = InetAddress.getByName("224.0.0.251")
    const val PORT = 5353

    class Result(val display: List<DisplayService>, val addresses: Map<String, InetAddress>)

    fun browse(names: List<Dns.Question>, timeoutMs: Int = 1500, iface: NetworkInterface? = null): Result {
        val disp = LinkedHashMap<String, DisplayService>()
        val addrs = LinkedHashMap<String, InetAddress>()
        val ptrs = LinkedHashSet<String>()
        val srv = HashMap<String, Dns.Record.Srv>()
        val txt = HashMap<String, Map<String, String>>()
        val sock = MulticastSocket(0)
        try {
            if (iface != null) sock.networkInterface = iface
            sock.timeToLive = 255
            sock.soTimeout = 200
            val q = Dns.query(names)
            val end = System.currentTimeMillis() + timeoutMs
            var nextSend = 0L
            val buf = ByteArray(9000)
            var sends = 0
            while (System.currentTimeMillis() < end) {
                if (System.currentTimeMillis() >= nextSend && sends < 3) {
                    try { sock.send(DatagramPacket(q, q.size, GROUP, PORT)) } catch (e: IOException) { Log.i(TAG, "send: $e") }
                    sends++
                    nextSend = System.currentTimeMillis() + 400
                }
                val p = DatagramPacket(buf, buf.size)
                try { sock.receive(p) } catch (e: SocketTimeoutException) { continue }
                val m = try { Dns.parse(p.data, p.length) } catch (e: IOException) { continue }
                if (!m.response) continue
                for (r in m.records) when (r) {
                    is Dns.Record.Ptr -> ptrs.add(r.target)
                    is Dns.Record.Srv -> srv[r.name.lowercase()] = r
                    is Dns.Record.Txt -> txt[r.name.lowercase()] = r.entries
                    is Dns.Record.Addr -> if (r.address is Inet4Address) addrs[r.name.lowercase()] = r.address
                    else -> {}
                }
            }
        } finally {
            sock.close()
        }
        for (inst in ptrs) {
            val s = srv[inst.lowercase()] ?: continue
            val label = inst.substringBefore("._")
            disp[inst] = DisplayService(label, s.target, s.port, addrs[s.target.lowercase()], txt[inst.lowercase()].orEmpty())
        }
        return Result(disp.values.toList(), addrs)
    }

    /** Find Miracast-over-LAN sinks and resolve [hosts] (e.g. "luxmips.local"). */
    fun discover(hosts: List<String> = listOf("luxmips.local"), timeoutMs: Int = 1500, iface: NetworkInterface? = null): Result {
        val qs = listOf(Dns.Question("_display._tcp.local", Dns.PTR, true)) + hosts.map { Dns.Question(it, Dns.A, true) }
        return browse(qs, timeoutMs, iface)
    }
}

/** luxremote's public "/whoami": {"mdns":"luxmips.local","port":8320}; null if nothing answers. */
object RemoteProbe {
    data class WhoAmI(val mdns: String, val port: Int)

    fun whoami(host: String, port: Int = 8320, timeoutMs: Int = 1500): WhoAmI? = try {
        Socket().use { s ->
            s.connect(InetSocketAddress(host, port), timeoutMs)
            s.soTimeout = timeoutMs
            s.getOutputStream().write("GET /whoami HTTP/1.1\r\nHost: $host:$port\r\nConnection: close\r\n\r\n".toByteArray())
            val r = s.getInputStream().readBytes().toString(Charsets.UTF_8)
            if (!r.startsWith("HTTP/1.1 200")) null
            else Json.obj(r.substringAfter("\r\n\r\n")).let { WhoAmI(it.str("mdns"), it.int("port", port)) }
        }
    } catch (e: Exception) { null }
}

/** luxcastd's discovery (lxproto.h): "LXC2? addr" -> "LXC2 2 TCP WEB SID IPV4 NAME" (v1 without IPV4). */
object Lxc2Probe {
    data class Receiver(val host: String, val tcpPort: Int, val webPort: Int, val sid: String, val name: String)
    const val PORT = 7330

    fun parse(text: String, from: String): Receiver? {
        val f = text.trim().split(' ', limit = 7)
        if (f.size < 5 || f[0] != "LXC2") return null
        return when (f[1]) {
            "1" -> Receiver(from, f[2].toIntOrNull() ?: return null, f[3].toIntOrNull() ?: 0, f[4], f.drop(5).joinToString(" "))
            "2" -> if (f.size < 6) null else Receiver(f[5], f[2].toIntOrNull() ?: return null, f[3].toIntOrNull() ?: 0, f[4], f.getOrElse(6) { "" })
            else -> null
        }
    }

    fun probe(targets: List<InetAddress>, timeoutMs: Int = 1200): List<Receiver> {
        val out = LinkedHashMap<String, Receiver>()
        DatagramSocket().use { s ->
            s.broadcast = true
            s.soTimeout = 200
            val q = "LXC2? addr".toByteArray()
            for (t in targets) try { s.send(DatagramPacket(q, q.size, t, PORT)) } catch (_: IOException) { }
            val end = System.currentTimeMillis() + timeoutMs
            val buf = ByteArray(1500)
            while (System.currentTimeMillis() < end) {
                val p = DatagramPacket(buf, buf.size)
                try { s.receive(p) } catch (e: SocketTimeoutException) { continue }
                parse(String(p.data, 0, p.length, Charsets.UTF_8), p.address.hostAddress)?.let { out[it.sid] = it }
            }
        }
        return out.values.toList()
    }
}

/**
 * Listens for stock HiChip receivers' announcements (224.0.0.252:8989). On Android the caller must
 * hold a WifiManager.MulticastLock (without it many phones filter multicast out).
 */
class HcListener(private val iface: NetworkInterface? = null) : java.io.Closeable {
    private val sock = MulticastSocket(null as java.net.SocketAddress?).apply {
        reuseAddress = true
        bind(InetSocketAddress(HcDiscovery.PORT))
        soTimeout = 500
        val g = InetSocketAddress(InetAddress.getByName(HcDiscovery.GROUP), HcDiscovery.PORT)
        if (iface != null) joinGroup(g, iface) else try { joinGroup(g, null) } catch (e: IOException) { Log.w("HcListener", "join: ${e.message}") }
    }

    /** Announcements until [timeoutMs] has passed (newest per device_name). */
    fun collect(timeoutMs: Int): List<HcAnnouncement> {
        val seen = LinkedHashMap<String, HcAnnouncement>()
        val end = System.currentTimeMillis() + timeoutMs
        val buf = ByteArray(2048)
        while (System.currentTimeMillis() < end) {
            val p = DatagramPacket(buf, buf.size)
            try { sock.receive(p) } catch (e: SocketTimeoutException) { continue } catch (e: IOException) { break }
            HcDiscovery.parse(String(p.data, 0, p.length, Charsets.UTF_8), p.address.hostAddress)?.let { seen[it.deviceName] = it }
        }
        return seen.values.toList()
    }

    override fun close() = sock.close()
}

/** UPnP media renderers (luxdlna) through SSDP; returns LOCATION URLs by address. */
object Ssdp {
    fun search(timeoutMs: Int = 1500, st: String = "urn:schemas-upnp-org:device:MediaRenderer:1"): Map<String, String> {
        val out = LinkedHashMap<String, String>()
        DatagramSocket().use { s ->
            s.soTimeout = 200
            val q = ("M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\nST: $st\r\n\r\n").toByteArray()
            val g = InetAddress.getByName("239.255.255.250")
            repeat(2) { try { s.send(DatagramPacket(q, q.size, g, 1900)) } catch (_: IOException) { } }
            val end = System.currentTimeMillis() + timeoutMs
            val buf = ByteArray(2048)
            while (System.currentTimeMillis() < end) {
                val p = DatagramPacket(buf, buf.size)
                try { s.receive(p) } catch (e: SocketTimeoutException) { continue }
                val t = String(p.data, 0, p.length, Charsets.UTF_8)
                val loc = t.lineSequence().firstOrNull { it.startsWith("LOCATION:", true) }?.substringAfter(':')?.trim()
                if (loc != null) out[p.address.hostAddress] = loc
            }
        }
        return out
    }
}
