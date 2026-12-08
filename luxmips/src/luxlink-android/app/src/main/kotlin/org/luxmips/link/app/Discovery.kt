// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.content.Context
import android.net.ConnectivityManager
import android.net.NetworkCapabilities
import android.net.wifi.WifiManager
import android.os.Build
import org.luxmips.link.discovery.HcListener
import org.luxmips.link.discovery.Lxc2Probe
import org.luxmips.link.discovery.Mdns
import org.luxmips.link.discovery.RemoteProbe
import org.luxmips.link.discovery.Ssdp
import org.luxmips.link.select.Device
import org.luxmips.link.select.Situation
import org.luxmips.link.util.Log
import java.net.Inet4Address
import java.net.InetAddress
import java.net.NetworkInterface
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicBoolean

/**
 * One list of projectors from every source: mDNS (_display._tcp of an open luxmiracast, the
 * luxmips.local name), luxremote's /whoami, luxcastd's LXC2 discovery, HiChip announcements on
 * 224.0.0.252:8989 (under a MulticastLock), UPnP renderers, Wi-Fi Direct peers with Wi-Fi Display
 * sink information, addresses typed by hand and pairings stored before.
 */
object Discovery {
    fun interface Listener { fun onDevices(list: List<Device>) }
    private const val TAG = "Discovery"
    private val devices = ConcurrentHashMap<String, Device>()
    private val listeners = CopyOnWriteArrayList<Listener>()
    private val running = AtomicBoolean()
    @Volatile private var thread: Thread? = null

    fun add(l: Listener) { listeners.add(l); l.onDevices(list()) }
    fun remove(l: Listener) { listeners.remove(l) }
    fun list(): List<Device> = devices.values.sortedWith(compareByDescending<Device> { it.luxmips }.thenBy { it.name })
    fun get(key: String): Device? = devices[key]

    private fun publish() { val l = list(); LinkApp.main.post { for (x in listeners) x.onDevices(l) } }

    /** Merge by address first, then by mDNS name; returns the stored key. */
    @Synchronized fun put(d: Device): String {
        // One projector seen several ways (stored pairing by name, mDNS, LXC2 by address): merge every
        // entry that shares an address, a name or a Wi-Fi Direct address, and keep the name as the key.
        val same = devices.values.filter { (d.host != null && it.host == d.host) || (d.mdnsHost != null && it.mdnsHost == d.mdnsHost) ||
            (d.p2pMac != null && it.p2pMac.equals(d.p2pMac, true)) || it.key == d.key }
        var merged = d
        for (e in same) merged = e.merge(merged)
        val key = (listOf(d) + same).firstNotNullOfOrNull { it.mdnsHost } ?: same.firstOrNull()?.key ?: d.key
        merged = merged.copy(key = key)
        // A LuxMIPS projector announces its Wi-Fi Direct address only while its Miracast app runs: remember
        // it, so "Wi-Fi Direct" stays a choice (the paired remote can open the app) after the app closes.
        if (merged.luxmips) {
            val mac = merged.p2pMac
            if (mac != null) { if (Prefs.p2pMacFor(key) != mac) Prefs.setP2pMac(key, mac) }
            else Prefs.p2pMacFor(key)?.let { merged = merged.copy(p2pMac = it) }
        }
        for (e in same) devices.remove(e.key)
        devices[key] = merged
        publish()
        return key
    }

    fun situation(c: Context, deviceKey: String?): Situation {
        val cm = c.getSystemService(Context.CONNECTIVITY_SERVICE) as ConnectivityManager
        val caps = cm.getNetworkCapabilities(cm.activeNetwork)
        val lan = caps != null && (caps.hasTransport(NetworkCapabilities.TRANSPORT_WIFI) || caps.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET))
        val p2p = c.packageManager.hasSystemFeature("android.hardware.wifi.direct")
        return Situation(lan, p2p, Build.VERSION.SDK_INT >= 29, deviceKey?.let { Prefs.remoteFor(it) } != null)
    }

    /** Scan in the background until [stop]; each round takes about 4 s, then every 10 s. */
    fun start(c: Context) {
        if (!running.compareAndSet(false, true)) return
        val ctx = c.applicationContext
        thread = Thread({
            while (running.get()) {
                try { round(ctx) } catch (e: Exception) { Log.w(TAG, "scan: ${e.message}") }
                var waited = 0
                while (running.get() && waited < 10_000) { Thread.sleep(250); waited += 250 }
            }
        }, "discovery").apply { isDaemon = true; start() }
    }

    fun stop() { running.set(false) }
    fun rescan(c: Context) { stop(); thread?.join(300); start(c) }

    private fun lanInterface(): NetworkInterface? = try {
        NetworkInterface.getNetworkInterfaces().toList().firstOrNull { ni ->
            ni.isUp && !ni.isLoopback && (ni.name.startsWith("wlan") || ni.name.startsWith("eth")) &&
                ni.inetAddresses.toList().any { it is Inet4Address }
        }
    } catch (e: Exception) { null }

    private fun broadcastAddress(ni: NetworkInterface?): InetAddress? =
        ni?.interfaceAddresses?.firstOrNull { it.address is Inet4Address }?.broadcast

    private fun round(c: Context) {
        val ni = lanInterface()
        // Stored pairings and hand-typed addresses first: they appear at once.
        for (k in Prefs.remoteKeys()) {
            val (host, port, _) = Prefs.remoteFor(k) ?: continue
            if (devices.values.none { it.key == k || it.host == host || it.mdnsHost == k })
                put(Device(key = k, name = k.removeSuffix(".local"), host = host.takeIf { it.first().isDigit() },
                    mdnsHost = k.takeIf { it.endsWith(".local") }, luxmips = true, remotePort = port, lastSeenMs = 0))
        }
        val r = try { Mdns.discover(listOf("luxmips.local"), 1500, ni) } catch (e: Exception) { Log.w(TAG, "mdns: ${e.message}"); null }
        val miracastHosts = HashSet<String>()
        r?.display?.forEach { d ->
            val ip = d.address?.hostAddress ?: r.addresses[d.host.lowercase()]?.hostAddress
            if (ip != null) miracastHosts.add(ip)
            put(Device(key = d.host.lowercase(), name = d.instance, host = ip, mdnsHost = d.host.lowercase(), miracastLan = true,
                miracastPort = d.port, p2pMac = d.txt["p2pMAC"], luxmips = d.host.startsWith("luxmips", true)))
        }
        // A projector whose Miracast app is closed: drop the flag (it is "open" only while seen).
        for (d in devices.values) if (d.miracastLan && d.host != null && d.host !in miracastHosts) devices[d.key] = d.copy(miracastLan = false)
        val hosts = LinkedHashSet<String>()
        // The system resolver also knows .local names (mDNS) on Android 12+: a second way in.
        if (r?.addresses?.containsKey("luxmips.local") != true) try {
            val a = InetAddress.getAllByName("luxmips.local").firstOrNull { it is Inet4Address }
            if (a != null) { hosts.add(a.hostAddress!!); put(Device(key = "luxmips.local", name = "luxmips", host = a.hostAddress, mdnsHost = "luxmips.local", luxmips = true)) }
        } catch (e: Exception) { Log.i(TAG, "resolver: $e") }
        r?.addresses?.forEach { (name, a) ->
            hosts.add(a.hostAddress!!)
            put(Device(key = name, name = name.removeSuffix(".local"), host = a.hostAddress, mdnsHost = name, luxmips = name.startsWith("luxmips")))
        }
        hosts.addAll(Prefs.manualHosts)
        Prefs.remoteKeys().mapNotNull { Prefs.remoteFor(it)?.first }.filter { it.first().isDigit() }.forEach { hosts.add(it) }
        for (h in hosts) RemoteProbe.whoami(h)?.let { w ->
            put(Device(key = w.mdns.ifEmpty { h }, name = w.mdns.removeSuffix(".local").ifEmpty { h }, host = h, mdnsHost = w.mdns.ifEmpty { null },
                luxmips = true, remotePort = w.port))
        }
        for (h in Prefs.manualHosts) if (devices.values.none { it.host == h }) put(Device(key = h, name = h, host = h))
        val targets = hosts.mapNotNull { try { InetAddress.getByName(it) } catch (e: Exception) { null } } + listOfNotNull(broadcastAddress(ni))
        try {
            val lx = Lxc2Probe.probe(targets, 800)
            Log.i(TAG, "LXC2 to ${targets.map { it.hostAddress }}: ${lx.map { it.host }}")
            for (rx in lx) put(Device(key = rx.host, name = rx.name.ifEmpty { rx.host }, host = rx.host, luxcast = true, luxmips = true))
        } catch (e: Exception) { Log.i(TAG, "lxc2: $e") }
        // HiChip receivers announce by multicast only: hold a MulticastLock while listening.
        val wm = c.applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
        val lock = wm.createMulticastLock("luxlink-discovery").apply { setReferenceCounted(false) }
        try {
            lock.acquire()
            HcListener(ni).use { l -> for (a in l.collect(1600)) put(Device(key = "hc:" + a.deviceName, name = a.deviceName, host = a.host, hclink = true)) }
            for ((ip, loc) in Ssdp.search(1000)) {
                if (devices.values.any { it.host == ip }) put(Device(key = ip, name = ip, host = ip, dlnaLocation = loc))
            }
        } catch (e: Exception) {
            Log.i(TAG, "multicast: $e")
        } finally {
            if (lock.isHeld) lock.release()
        }
        Log.i(TAG, "round on ${ni?.name}: mDNS ${r?.addresses?.size ?: -1} names, ${r?.display?.size ?: -1} Miracast; probed ${hosts.size} hosts; ${devices.size} devices")
        // HiChip entries expire after 5 s without an announcement (as on the receiver's side).
        val now = System.currentTimeMillis()
        devices.values.filter { it.hclink && !it.luxmips && it.key.startsWith("hc:") && now - it.lastSeenMs > 15_000 }.forEach { devices.remove(it.key) }
        publish()
    }
}
