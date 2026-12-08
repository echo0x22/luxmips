// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.content.Intent
import android.os.Bundle
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import org.luxmips.link.R
import org.luxmips.link.app.Ui.T
import org.luxmips.link.app.Ui.dp
import org.luxmips.link.hclink.HcQr
import org.luxmips.link.remote.PairingUrl
import org.luxmips.link.select.Device
import org.luxmips.link.select.Transport
import org.luxmips.link.select.TransportSelector

/**
 * Home: one projector at a time, told in words. Not paired yet: the only thing to do is to pair
 * (the projector shows its code, the camera opens). Paired: cast, or the remote. Casting: the lens
 * fans out into the spectrum, and Stop. Everything technical waits behind "Details".
 */
class MainActivity : BaseActivity(), Discovery.Listener, CastState.Listener, RemoteHub.Listener {
    companion object { const val REQ_SCAN = 10 }

    private lateinit var lens: LensView
    private lateinit var status: TextView
    private lateinit var body: LinearLayout
    private var devices: List<Device> = emptyList()
    private var cast = CastState.Snapshot(false)

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val root = Ui.col(this).apply { setPadding(dp(24), dp(18), dp(24), dp(28)); clipToPadding = false; clipChildren = false }
        val head = Ui.row(this, Gravity.CENTER_VERTICAL)
        head.addView(Ui.wordmark(this), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        head.addView(Ui.text(this, getString(R.string.settings), T.SMALL, Ui.DIM).apply {
            setPaddingRelative(dp(16), dp(12), 0, dp(12)); minHeight = dp(48); gravity = Gravity.CENTER_VERTICAL
            setOnClickListener { Ui.tick(it); startActivity(Intent(this@MainActivity, SettingsActivity::class.java)) }
        })
        root.addView(head)
        lens = LensView(this)
        root.addView(lens, Ui.lp(top = dp(18), bottom = dp(6)))
        body = Ui.col(this)
        root.addView(body)
        status = Ui.text(this, "", T.SMALL, Ui.MUTE)
        val scroll = Ui.scroller(this, root).apply { isFillViewport = true }
        val top = Ui.constrained(this, scroll)
        setContentView(top)
        Ui.edgeToEdge(this, top)
        handleLink(intent)
    }

    override fun onNewIntent(intent: Intent) { super.onNewIntent(intent); handleLink(intent) }

    /** The projector's pairing link opened with us (http://luxmips.local/#t=...). */
    private fun handleLink(i: Intent?) {
        i?.dataString?.let { PairingUrl.parse(it) }?.let { pairWith(it) }
        i?.getStringExtra(QrScanActivity.EXTRA_TEXT)?.let { i.removeExtra(QrScanActivity.EXTRA_TEXT); handleCode(it) }
    }

    override fun onStart() {
        super.onStart()
        Discovery.add(this)
        if (LanAccess.granted(this)) Discovery.start(this)
        CastState.add(this); RemoteHub.add(this)
        // The projector paired last: its remote connects now, before discovery has found it again.
        (current()?.let { key(it) } ?: Prefs.lastDevice)?.takeIf { Prefs.remoteFor(it) != null && LanAccess.granted(this) }?.let { RemoteHub.use(it) }
        RemoteHub.retain()
    }

    override fun onStop() {
        Discovery.remove(this)
        if (!CastState.now.active) Discovery.stop()
        CastState.remove(this); RemoteHub.remove(this); RemoteHub.release()
        super.onStop()
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        if (requestCode == LanAccess.REQUEST && LanAccess.granted(this)) { Discovery.start(this); RemoteHub.reconnectNow() }
        render()
    }

    override fun onResume() {
        super.onResume()
        // Granted meanwhile in the app's settings page: start searching now.
        if (LanAccess.granted(this)) { Discovery.start(this) }
        render()
    }

    override fun onDevices(list: List<Device>) { devices = list; render() }
    override fun onRemoteStatus(status: RemoteHub.Status) = render()
    override fun onCast(s: CastState.Snapshot) {
        val ended = cast.active && !s.active
        cast = s
        render()
        if (ended && s.error != null) { toast(s.error); CastState.set(s.copy(error = null)) }
    }

    private fun key(d: Device) = d.mdnsHost ?: d.key
    private fun shown() = devices.filter { it.luxmips || it.miracastLan || it.hclink || it.p2pSink || it.hclinkP2pName != null }
    private fun current(): Device? { val s = shown(); return s.firstOrNull { key(it) == Prefs.lastDevice } ?: s.firstOrNull { it.luxmips } ?: s.firstOrNull() }

    private fun render() {
        body.removeAllViews()
        val d = current()
        if (cast.active) return renderCasting()
        if (!LanAccess.granted(this)) return renderLanAccess()
        if (d == null) return renderSearching()
        val k = key(d)
        val paired = Prefs.remoteFor(k) != null
        if (paired && RemoteHub.key != k && LanAccess.granted(this)) RemoteHub.use(k)
        lens.state = if (RemoteHub.status == RemoteHub.Status.CONNECTING && paired) LensView.State.BUSY else LensView.State.READY
        body.addView(Ui.text(this, d.name, T.HERO), Ui.lp(top = dp(4)))
        when {
            d.luxmips && !paired -> {
                body.addView(Ui.text(this, getString(R.string.home_unpaired), T.LIST), Ui.lp(top = dp(10), bottom = dp(18)))
                body.addView(Ui.action(this, getString(R.string.pair_phone), getString(R.string.pair_phone_sub), lit = true) { pair(d) })
                body.addView(Ui.action(this, getString(R.string.cast_no_remote), getString(R.string.cast_no_remote_sub)) { castWithoutRemote(d) })
            }
            d.luxmips -> {
                body.addView(statusLine(d), Ui.lp(top = dp(6), bottom = dp(14)))
                body.addView(Ui.action(this, getString(R.string.cast_screen), getString(R.string.cast_screen_sub), lit = true) { castTo(d) })
                body.addView(Ui.action(this, getString(R.string.remote), getString(R.string.remote_sub)) { openRemote(d) })
            }
            else -> {
                body.addView(Ui.text(this, getString(if (d.hclink) R.string.home_hichip else R.string.home_sink), T.LIST), Ui.lp(top = dp(10), bottom = dp(18)))
                body.addView(Ui.action(this, getString(R.string.cast_screen), null, lit = true) { castTo(d) })
            }
        }
        if (!(d.luxmips && paired)) body.addView(Ui.text(this, getString(R.string.about_connection), T.SMALL, Ui.LUX, semiBold = true).apply {
            setPaddingRelative(0, dp(16), dp(16), dp(6)); minHeight = dp(48); setOnClickListener { Ui.tick(it); details(d) }
        }, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT))
        body.addView(Ui.group(this, getString(R.string.other_projector)))
        for (o in shown().filter { it !== d }) body.addView(Ui.action(this, o.name, kindOf(o)) { Prefs.lastDevice = key(o); render() })
        footer(false)
    }

    private fun statusLine(d: Device): LinearLayout {
        val r = Ui.row(this)
        val k = key(d)
        val (txt, col) = when {
            RemoteHub.key == k && RemoteHub.status == RemoteHub.Status.PAIRED -> getString(R.string.st_paired) to Ui.MEDIA
            RemoteHub.key == k && RemoteHub.status == RemoteHub.Status.CONNECTING -> getString(R.string.st_connecting) to Ui.LUX
            else -> getString(R.string.st_offline) to Ui.MUTE
        }
        r.addView(View(this).apply { background = Ui.Dot(this@MainActivity, col) }, LinearLayout.LayoutParams(dp(8), dp(8)))
        r.addView(Ui.text(this, txt, T.LIST).apply { if (RemoteHub.status == RemoteHub.Status.OFFLINE) setOnClickListener { RemoteHub.reconnectNow() } },
            Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f, start = dp(10)))
        r.addView(Ui.text(this, getString(R.string.details_link), T.SMALL, Ui.LUX, semiBold = true).apply {
            setPaddingRelative(dp(16), dp(10), 0, dp(10)); minHeight = dp(48); gravity = Gravity.CENTER_VERTICAL
            setOnClickListener { Ui.tick(it); details(d) }
        })
        return r
    }

    /** Android 17: before the first search, say why the permission is needed, then ask once. */
    private fun renderLanAccess() {
        lens.state = LensView.State.IDLE
        body.addView(Ui.text(this, getString(R.string.lan_title), T.HERO), Ui.lp(top = dp(4)))
        body.addView(Ui.text(this, getString(R.string.lan_why), T.LIST), Ui.lp(top = dp(10), bottom = dp(18)))
        when (LanAccess.state(this)) {
            LanAccess.State.SETTINGS -> {
                body.addView(Ui.text(this, getString(R.string.lan_denied), T.SMALL, Ui.DIM), Ui.lp(bottom = dp(10)))
                body.addView(Ui.action(this, getString(R.string.lan_open_settings), getString(R.string.lan_open_settings_sub), lit = true) { LanAccess.openSettings(this) })
            }
            else -> body.addView(Ui.action(this, getString(R.string.lan_allow), getString(R.string.lan_allow_sub), lit = true) { LanAccess.request(this) })
        }
    }

    private fun renderSearching() {
        lens.state = LensView.State.IDLE
        body.addView(Ui.text(this, getString(R.string.searching_title), T.HERO), Ui.lp(top = dp(4)))
        body.addView(Ui.text(this, getString(R.string.searching_sub), T.LIST), Ui.lp(top = dp(10), bottom = dp(18)))
        body.addView(Ui.action(this, getString(R.string.scan_code), getString(R.string.scan_code_sub), lit = true) { scan(null) })
        footer(true)
    }

    private fun renderCasting() {
        lens.state = if (cast.fps > 0) LensView.State.CASTING else LensView.State.BUSY
        body.addView(Ui.text(this, cast.device, T.HERO), Ui.lp(top = dp(4)))
        body.addView(Ui.text(this, cast.status, T.LIST), Ui.lp(top = dp(10)))
        if (cast.fps > 0) body.addView(Ui.text(this, getString(R.string.details_link), T.SMALL, Ui.LUX, semiBold = true).apply {
            setPaddingRelative(0, dp(12), dp(16), dp(4)); minHeight = dp(48)
            setOnClickListener { Ui.tick(it); Ui.sheet(this@MainActivity, getString(R.string.details_link), getString(R.string.cast_numbers, cast.fps, cast.kbps / 1000.0)) { c, d ->
                c.addView(Ui.action(this@MainActivity, getString(R.string.close), null, chevron = false) { d.dismiss() }, Ui.lp(top = dp(10)))
            } }
        }, Ui.lp(ViewGroup.LayoutParams.WRAP_CONTENT))
        body.addView(View(this), Ui.lp(h = dp(18)))
        body.addView(Ui.action(this, getString(R.string.stop_cast), null, lit = true, accent = Ui.CAST) { CastService.stop(this) })
        current()?.takeIf { it.luxmips && Prefs.remoteFor(key(it)) != null }?.let { d ->
            body.addView(Ui.action(this, getString(R.string.remote), getString(R.string.remote_sub)) { openRemote(d) })
        }
    }

    private fun footer(searching: Boolean) {
        if (searching) body.addView(View(this), Ui.lp(h = dp(18)))
        if (!searching) body.addView(Ui.action(this, getString(R.string.scan_code), null) { scan(null) })
        body.addView(Ui.action(this, getString(R.string.add_address), null) { addByAddress() })
        body.addView(Ui.action(this, getString(R.string.search_again), null) { Discovery.rescan(this); toast(getString(R.string.searching_title)) })
    }

    private fun kindOf(d: Device) = getString(when {
        d.luxmips -> R.string.kind_luxmips
        d.hclink || d.hclinkP2pName != null -> R.string.kind_hichip
        else -> R.string.kind_sink
    })

    // ---------------------------------------------------------------- actions
    private fun pair(d: Device) { Prefs.lastDevice = key(d); scan(d.host ?: d.mdnsHost) }

    private fun scan(host: String?) {
        @Suppress("DEPRECATION")
        startActivityForResult(Intent(this, QrScanActivity::class.java).putExtra(QrScanActivity.EXTRA_HOST, host), REQ_SCAN)
    }

    private fun openRemote(d: Device) { Prefs.lastDevice = key(d); RemoteHub.use(key(d)); startActivity(Intent(this, RemoteActivity::class.java)) }

    private fun castTo(d: Device) {
        val best = TransportSelector.best(d, Discovery.situation(this, key(d)), Prefs.override(key(d)))
            ?: return toast(getString(R.string.no_transport))
        Prefs.lastDevice = key(d)
        CastStartActivity.start(this, d.key, best.transport)
    }

    private fun castWithoutRemote(d: Device) {
        Ui.sheet(this, getString(R.string.cast_no_remote), getString(R.string.cast_no_remote_steps)) { c, dlg ->
            c.addView(Ui.action(this, getString(R.string.start), null, lit = true) { dlg.dismiss(); castTo(d) }, Ui.lp(top = dp(10)))
            c.addView(Ui.action(this, getString(R.string.cancel), null, chevron = false) { dlg.dismiss() })
        }
    }

    private fun transportName(t: Transport) = getString(when (t) {
        Transport.MIRACAST_LAN -> R.string.t_miracast_lan
        Transport.MIRACAST_P2P -> R.string.t_miracast_p2p
        Transport.HCLINK_LAN -> R.string.t_hclink_lan
        Transport.HCLINK_P2P -> R.string.t_hclink_p2p
    })

    private fun reason(t: Transport) = getString(when (t) {
        Transport.MIRACAST_LAN -> R.string.r_miracast_lan
        Transport.HCLINK_LAN -> R.string.r_hclink_lan
        Transport.MIRACAST_P2P -> R.string.r_miracast_p2p
        Transport.HCLINK_P2P -> R.string.r_hclink_p2p
    })

    /** Everything technical, on request: how it connects and why, the address, another way, forget. */
    private fun details(d: Device) {
        val k = key(d)
        val ranked = TransportSelector.rank(d, Discovery.situation(this, k), Prefs.override(k))
        val best = ranked.firstOrNull { it.available }
        val text = buildString {
            append(if (best != null) transportName(best.transport) + ". " + reason(best.transport) else getString(R.string.no_transport))
            append("\n\n").append(listOfNotNull(d.mdnsHost, d.host).distinct().joinToString("  "))
        }
        Ui.sheet(this, getString(R.string.about_connection), text) { c, dlg ->
            if (ranked.size > 1 || Prefs.override(k) != null) {
                c.addView(Ui.text(this, getString(R.string.connect_how), T.SMALL, Ui.MUTE), Ui.lp(top = dp(14)))
                val opts = listOf(getString(R.string.auto_best) to "") + ranked.filter { it.available }.map { transportName(it.transport) to it.transport.id }
                c.addView(Ui.col(this).apply {
                    for (o in opts) addView(Ui.choices(this@MainActivity, listOf(o), Prefs.override(k)?.id ?: "") { v ->
                        Prefs.setOverride(k, Transport.of(v.ifEmpty { null })); dlg.dismiss(); render()
                    })
                })
            }
            if (Prefs.remoteFor(k) != null) c.addView(Ui.action(this, getString(R.string.forget_projector), getString(R.string.forget_projector_sub)) {
                Prefs.forgetRemote(k); RemoteHub.disconnect(); dlg.dismiss(); render()
            }, Ui.lp(top = dp(10)))
            c.addView(Ui.action(this, getString(R.string.close), null, chevron = false) { dlg.dismiss() })
        }
    }

    @Deprecated("Activity result API without AndroidX")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode != REQ_SCAN || resultCode != RESULT_OK) return
        handleCode(data?.getStringExtra(QrScanActivity.EXTRA_TEXT) ?: return)
    }

    /** A scanned code: our projector's pairing link, or a HiChip receiver's connection code. */
    private fun handleCode(text: String) {
        PairingUrl.parse(text)?.let { return pairWith(it) }
        HcQr.parse(text)?.let { q ->
            if (q.isP2p) {
                Discovery.put(Device(key = "hcqr:" + q.name, name = q.name.ifEmpty { q.p2pMac }, p2pMac = q.p2pMac.lowercase(), hclinkP2pName = q.name))
                toast(getString(R.string.hc_qr_added, q.name))
            } else toast(getString(R.string.hc_qr_ap, q.ssid))
            return
        }
        toast(getString(R.string.qr_unknown))
    }

    private fun pairWith(p: PairingUrl) {
        // Keep the name the projector is known by (its mDNS name), so a new DHCP address does not matter.
        val key = current()?.takeIf { it.host == p.host || it.mdnsHost == p.host }?.let { key(it) } ?: p.host
        RemoteHub.pair(p, key)
        if (p.host.first().isDigit()) Prefs.addManualHost(p.host)
        Discovery.put(Device(key = key, name = key.removeSuffix(".local"), host = p.host.takeIf { it.first().isDigit() },
            mdnsHost = p.host.takeIf { it.endsWith(".local") } ?: key.takeIf { it.endsWith(".local") }, luxmips = true, remotePort = p.port))
        toast(getString(R.string.paired_with, key.removeSuffix(".local")))
        render()
    }

    private fun addByAddress() {
        val f = Ui.field(this, "192.168.1.20", uri = true)
        Ui.sheet(this, getString(R.string.add_address), getString(R.string.add_address_sub)) { c, dlg ->
            c.addView(f, Ui.lp(top = dp(6)))
            c.addView(Ui.action(this, getString(R.string.add), null, lit = true) {
                val t = f.text.toString().trim()
                dlg.dismiss()
                if (t.isEmpty()) return@action
                PairingUrl.parse(t)?.let { pairWith(it); return@action }
                Prefs.addManualHost(t.substringBefore(':').removePrefix("http://"))
                Discovery.rescan(this)
            }, Ui.lp(top = dp(12)))
            c.addView(Ui.action(this, getString(R.string.cancel), null, chevron = false) { dlg.dismiss() })
        }
        f.requestFocus()
    }

    private fun toast(s: String) = Toast.makeText(this, s, Toast.LENGTH_LONG).show()
}
