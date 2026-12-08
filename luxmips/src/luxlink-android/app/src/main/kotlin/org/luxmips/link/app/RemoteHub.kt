// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import org.luxmips.link.remote.LuxRemoteClient
import org.luxmips.link.remote.PairInfo
import org.luxmips.link.remote.PairingUrl
import org.luxmips.link.remote.RemoteApp
import org.luxmips.link.remote.RemoteState
import org.luxmips.link.util.Log
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.Executors

/**
 * The one remote connection of the app (to the projector chosen last). Connects with the stored
 * pairing, reconnects with back-off while anyone is interested, tells listeners on the main thread.
 */
object RemoteHub {
    interface Listener {
        fun onRemoteStatus(status: Status) {}
        fun onRemoteState(state: RemoteState) {}
        fun onApps(apps: List<RemoteApp>) {}
        fun onRemoteMessage(type: String, m: Map<String, Any?>) {}
    }

    enum class Status { NONE, CONNECTING, PAIRED, OFFLINE, UNPAIRED }

    private const val TAG = "RemoteHub"
    private val io = Executors.newSingleThreadExecutor { Thread(it, "remote-hub").apply { isDaemon = true } }
    private val listeners = CopyOnWriteArrayList<Listener>()
    @Volatile var client: LuxRemoteClient? = null; private set
    @Volatile var status = Status.NONE; private set
    @Volatile var key: String? = null; private set
    @Volatile var rttMs = -1; private set
    /** Counts round-trip samples, so a reader can tell a fresh one from the last one again. */
    @Volatile var rttSeq = 0; private set
    @Volatile private var wanted = 0
    private var backoff = 400L
    private var retry: Runnable? = null

    fun add(l: Listener) { listeners.add(l); l.onRemoteStatus(status); client?.state?.let(l::onRemoteState); client?.apps?.takeIf { it.isNotEmpty() }?.let(l::onApps) }
    fun remove(l: Listener) { listeners.remove(l) }

    private fun post(f: (Listener) -> Unit) = LinkApp.main.post { for (l in listeners) f(l) }
    private fun setStatus(s: Status) { status = s; post { it.onRemoteStatus(s) } }

    val ready get() = client?.isOpen == true

    /** Store a pairing (from the QR code) and connect to it. [deviceKey]: mDNS name or address. */
    fun pair(link: PairingUrl, deviceKey: String = link.host) {
        Prefs.saveRemote(deviceKey, link.host, link.port, link.token)
        Prefs.lastDevice = deviceKey
        use(deviceKey, force = true)
    }

    /** Hold a connection to [deviceKey]'s remote while [retain]ed. */
    fun use(deviceKey: String, force: Boolean = false) {
        if (!force && key == deviceKey && (status == Status.PAIRED || status == Status.CONNECTING)) return
        key = deviceKey
        disconnect(silent = true)
        connect()
    }

    fun retain() { wanted++; if (status == Status.OFFLINE || status == Status.NONE) connect() }
    fun release() { wanted = maxOf(0, wanted - 1) }

    private fun connect() {
        val k = key ?: return
        val (stored, port, token) = Prefs.remoteFor(k) ?: return setStatus(Status.NONE)
        // A .local name (the menu's QR) is not resolvable by every phone's resolver: use the
        // address discovery found for it (mDNS, the remote's whoami, LXC2) when there is one.
        val host = if (stored.endsWith(".local", true))
            (Discovery.get(k)?.host ?: Discovery.list().firstOrNull { it.mdnsHost.equals(stored, true) && it.host != null }?.host ?: stored)
        else stored
        retry?.let { LinkApp.main.removeCallbacks(it) }
        setStatus(Status.CONNECTING)
        io.execute {
            val c = LuxRemoteClient(host, port, token, object : LuxRemoteClient.Listener {
                override fun onPaired(info: PairInfo) { backoff = 400; setStatus(Status.PAIRED) }
                override fun onState(state: RemoteState) { post { it.onRemoteState(state) } }
                override fun onApps(apps: List<RemoteApp>) { post { it.onApps(apps) } }
                override fun onRtt(ms: Int) { rttMs = ms; rttSeq++; post { it.onRemoteMessage("rtt", mapOf("ms" to ms)) } }
                override fun onMessage(type: String, m: Map<String, Any?>) { post { it.onRemoteMessage(type, m) } }
                override fun onTokenRotated(newToken: String) = Prefs.saveRemote(k, stored, port, newToken)
                override fun onClosed(reason: String, unpaired: Boolean) = closed(this@RemoteHub.client, reason, unpaired)
            })
            try {
                c.connect()
                client = c
            } catch (e: LuxRemoteClient.Denied) {
                Log.w(TAG, "pairing refused for $k")
                Prefs.forgetRemote(k)
                setStatus(Status.UNPAIRED)
            } catch (e: Exception) {
                Log.i(TAG, "remote $host:$port: ${e.message}")
                // The address may have moved (DHCP): try the mDNS name the projector gave us once.
                scheduleRetry()
            }
        }
    }

    private fun closed(c: LuxRemoteClient?, reason: String, unpaired: Boolean) {
        if (c != null && client !== c && client != null) return
        client = null
        if (unpaired) { key?.let(Prefs::forgetRemote); setStatus(Status.UNPAIRED); return }
        if (reason == "closed by us") return
        scheduleRetry()
    }

    private fun scheduleRetry() {
        setStatus(Status.OFFLINE)
        if (wanted <= 0) return
        val r = Runnable { connect() }
        retry = r
        LinkApp.main.postDelayed(r, backoff)
        backoff = minOf(backoff * 17 / 10, 5000)
    }

    fun reconnectNow() { backoff = 400; connect() }

    /** Discovery found (or moved) the projector's address: an offline remote tries again at once. */
    private val onDevices = Discovery.Listener { list ->
        val k = key ?: return@Listener
        if (status == Status.OFFLINE && list.any { (it.key == k || it.mdnsHost == k) && it.host != null }) reconnectNow()
    }
    init { Discovery.add(onDevices) }

    fun disconnect(silent: Boolean = false) {
        retry?.let { LinkApp.main.removeCallbacks(it) }
        val c = client
        client = null
        if (c != null) io.execute { c.close() }
        if (!silent) setStatus(Status.NONE)
    }

    /** Run [f] with the client on the I/O thread (network calls must stay off the main thread). */
    fun send(f: (LuxRemoteClient) -> Unit) {
        val c = client ?: return
        io.execute { try { f(c) } catch (e: Exception) { Log.w(TAG, "command: ${e.message}") } }
    }
}
