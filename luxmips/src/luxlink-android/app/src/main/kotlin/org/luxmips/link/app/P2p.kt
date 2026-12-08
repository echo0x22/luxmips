// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.annotation.SuppressLint
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.net.NetworkInfo
import android.net.wifi.WpsInfo
import android.net.wifi.p2p.WifiP2pConfig
import android.net.wifi.p2p.WifiP2pDevice
import android.net.wifi.p2p.WifiP2pInfo
import android.net.wifi.p2p.WifiP2pManager
import android.os.Build
import android.os.Looper
import org.luxmips.link.select.Device
import org.luxmips.link.util.Log
import java.net.Inet4Address
import java.net.InetAddress
import java.net.NetworkInterface
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit

/**
 * Wi-Fi Direct for both casting paths:
 * - Miracast: find peers that are Wi-Fi Display sinks (their WFD information, Android 11+), connect
 *   (PBC), then wait for the sink's RTSP connection on the group. A normal app cannot set its own
 *   WFD information element (Android reserves that for system apps), so the sink uses the default
 *   RTSP port 7236, where we listen.
 * - HiChip (its QR code with m=p2p): the phone becomes group owner (intent 15), as the stock app
 *   does, and finds the receiver by its multicast announcement on the group.
 * All calls block the calling worker thread (never the main thread).
 */
@SuppressLint("MissingPermission")
class P2p(private val ctx: Context) {
    companion object { private const val TAG = "P2p" }

    private val mgr = ctx.getSystemService(Context.WIFI_P2P_SERVICE) as WifiP2pManager?
    private var ch: WifiP2pManager.Channel? = null
    @Volatile var peers: List<WifiP2pDevice> = emptyList(); private set
    @Volatile private var info: WifiP2pInfo? = null
    private var receiver: BroadcastReceiver? = null
    private val connected = CountDownLatch(1)
    private val enabled = CountDownLatch(1)
    private var peersChanged: (() -> Unit)? = null

    val available get() = mgr != null

    fun open(onPeers: (() -> Unit)? = null): Boolean {
        val m = mgr ?: return false
        peersChanged = onPeers
        ch = m.initialize(ctx, Looper.getMainLooper(), null)
        val r = object : BroadcastReceiver() {
            override fun onReceive(c: Context, i: Intent) {
                when (i.action) {
                    WifiP2pManager.WIFI_P2P_STATE_CHANGED_ACTION ->
                        if (i.getIntExtra(WifiP2pManager.EXTRA_WIFI_STATE, -1) == WifiP2pManager.WIFI_P2P_STATE_ENABLED) enabled.countDown()
                    WifiP2pManager.WIFI_P2P_PEERS_CHANGED_ACTION -> m.requestPeers(ch) { l -> peers = l.deviceList.toList(); peersChanged?.invoke() }
                    WifiP2pManager.WIFI_P2P_CONNECTION_CHANGED_ACTION -> {
                        @Suppress("DEPRECATION")
                        val ni = i.getParcelableExtra<NetworkInfo>(WifiP2pManager.EXTRA_NETWORK_INFO)
                        @Suppress("DEPRECATION")
                        if (ni?.isConnected == true) m.requestConnectionInfo(ch) { inf -> if (inf?.groupFormed == true) { info = inf; connected.countDown() } }
                    }
                }
            }
        }
        val f = IntentFilter().apply {
            addAction(WifiP2pManager.WIFI_P2P_STATE_CHANGED_ACTION)
            addAction(WifiP2pManager.WIFI_P2P_PEERS_CHANGED_ACTION)
            addAction(WifiP2pManager.WIFI_P2P_CONNECTION_CHANGED_ACTION)
        }
        if (Build.VERSION.SDK_INT >= 33) ctx.registerReceiver(r, f, Context.RECEIVER_NOT_EXPORTED) else ctx.registerReceiver(r, f)
        receiver = r
        return true
    }

    private fun call(what: String, f: (WifiP2pManager.ActionListener) -> Unit): Boolean {
        val l = CountDownLatch(1)
        var ok = false
        f(object : WifiP2pManager.ActionListener {
            override fun onSuccess() { ok = true; l.countDown() }
            override fun onFailure(reason: Int) { Log.w(TAG, "$what failed: $reason"); l.countDown() }
        })
        l.await(10, TimeUnit.SECONDS)
        return ok
    }

    /**
     * Search for peers once Wi-Fi Direct is up (Android creates the P2P interface only when the first app
     * opens a channel; Settings also waits for WIFI_P2P_STATE_ENABLED). A search that runs but never finds
     * anything usually means the radio may not leave its channel: see CastService.wifiLock.
     */
    fun discover(): Boolean {
        if (!enabled.await(8, TimeUnit.SECONDS)) Log.w(TAG, "Wi-Fi Direct not reported enabled; searching anyway")
        return call("discoverPeers") { mgr!!.discoverPeers(ch, it) }
    }

    /** Peers that say they are Wi-Fi Display sinks (session available), as devices for the list. */
    fun sinks(): List<Device> = peers.mapNotNull { p ->
        if (Build.VERSION.SDK_INT >= 30) {
            val wfd = p.wfdInfo
            // primary sink or dual role, with Wi-Fi Display on
            if (wfd == null || !wfd.isEnabled || (wfd.deviceType != 1 && wfd.deviceType != 3)) return@mapNotNull null
        }
        Device(key = "p2p:" + p.deviceAddress.lowercase(), name = p.deviceName.ifEmpty { p.deviceAddress }, p2pMac = p.deviceAddress.lowercase(),
            p2pSink = true, luxmips = p.deviceName.contains("LuxMIPS", true))
    }

    /**
     * Connect to [mac] and wait for the group ([timeoutS]). [goIntent] 0..15 (-1: let Android choose).
     * [requested] runs once the request is on its way (the peer may now ask its user).
     * luxmiracast wants to be group owner (its group then shares the projector's Wi-Fi channel);
     * HiChip receivers want the phone to be.
     */
    /** The group is up. */
    val isConnected get() = connected.count == 0L

    fun connect(mac: String, goIntent: Int, timeoutS: Long = 60, requested: (() -> Unit)? = null): WifiP2pInfo? {
        val m = mgr ?: return null
        enabled.await(8, TimeUnit.SECONDS)
        call("cancelConnect") { m.cancelConnect(ch, it) }
        if (goIntent == 15) call("removeGroup") { m.removeGroup(ch, it) }
        discover()
        // Wait for the peer to be seen: Android drops a connect to an address its search has not found
        // ("Dropping connect request"). A search that finds nothing is restarted every 8 s.
        val end = System.currentTimeMillis() + 24_000
        var restart = System.currentTimeMillis() + 8_000
        while (System.currentTimeMillis() < end && peers.none { it.deviceAddress.equals(mac, true) }) {
            Thread.sleep(300)
            if (System.currentTimeMillis() > restart) {
                Log.i(TAG, "peer not seen yet: restarting the search")
                call("stopPeerDiscovery") { m.stopPeerDiscovery(ch, it) }
                discover()
                restart = System.currentTimeMillis() + 8_000
            }
        }
        Log.i(TAG, if (peers.any { it.deviceAddress.equals(mac, true) }) "peer found" else "peer not found; connecting anyway")
        val cfg = WifiP2pConfig().apply {
            deviceAddress = mac
            wps.setup = WpsInfo.PBC
            if (goIntent >= 0) groupOwnerIntent = goIntent
        }
        if (!call("connect") { m.connect(ch, cfg, it) }) return null
        requested?.invoke()
        return if (connected.await(timeoutS, TimeUnit.SECONDS)) info else null
    }

    /** Our address on the group (the GO is 192.168.49.1 when Android is the owner). */
    fun localAddress(): InetAddress? = try {
        NetworkInterface.getNetworkInterfaces().toList().filter { it.name.startsWith("p2p") && it.isUp }
            .flatMap { it.inetAddresses.toList() }.firstOrNull { it is Inet4Address }
    } catch (e: Exception) { null }

    fun groupInterface(): NetworkInterface? = try {
        NetworkInterface.getNetworkInterfaces().toList().firstOrNull { it.name.startsWith("p2p") && it.isUp && it.inetAddresses.toList().any { a -> a is Inet4Address } }
    } catch (e: Exception) { null }

    fun close(removeGroup: Boolean) {
        val m = mgr
        if (m != null && ch != null) {
            if (removeGroup) call("removeGroup") { m.removeGroup(ch, it) }
            call("stopPeerDiscovery") { m.stopPeerDiscovery(ch, it) }
        }
        receiver?.let { try { ctx.unregisterReceiver(it) } catch (_: Exception) { } }
        receiver = null
        if (Build.VERSION.SDK_INT >= 27) ch?.close()
        ch = null
    }
}
