// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.content.Intent
import android.os.Bundle
import android.view.View
import android.widget.LinearLayout
import android.widget.TextView
import org.luxmips.link.R
import org.luxmips.link.app.Ui.T
import org.luxmips.link.app.Ui.dp
import org.luxmips.link.discovery.Mdns
import org.luxmips.link.remote.LuxRemoteClient
import org.luxmips.link.util.Log
import org.luxmips.link.youtube.LinkRouter
import org.luxmips.link.youtube.YouTubeClient
import java.net.Inet4Address
import java.net.InetAddress
import java.net.NetworkInterface

/**
 * "Share -> LuxLink" target for text/plain links:
 * - YouTube video links go directly to the projector's luxyoutube receiver (:8321).
 * - Every other http(s) link goes through the paired remote's authenticated "open" command to
 *   the projector's browser (LuxSurf), launching it if needed.
 */
class ShareActivity : BaseActivity() {
    companion object {
        private const val TAG = "ShareLink"
    }

    private lateinit var lens: LensView
    private lateinit var titleView: TextView
    private lateinit var statusView: TextView
    private lateinit var detailView: TextView
    private lateinit var actions: LinearLayout

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val root = Ui.col(this).apply { setPadding(dp(24), dp(24), dp(24), dp(28)) }
        root.addView(Ui.wordmark(this))
        lens = LensView(this).apply { state = LensView.State.BUSY }
        root.addView(lens, Ui.lp(top = dp(18), bottom = dp(6)))
        titleView = Ui.text(this, getString(R.string.share_title), T.HERO)
        root.addView(titleView, Ui.lp(top = dp(4)))
        statusView = Ui.text(this, "", T.LIST)
        root.addView(statusView, Ui.lp(top = dp(10)))
        detailView = Ui.monoText(this, "", 13f, Ui.MUTE).apply { maxLines = 2 }
        root.addView(detailView, Ui.lp(top = dp(10)))
        actions = Ui.col(this)
        root.addView(actions, Ui.lp(top = dp(18)))
        val top = Ui.constrained(this, Ui.scroller(this, root))
        setContentView(top)
        Ui.edgeToEdge(this, top)
        handleShare(intent)
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        handleShare(intent)
    }

    private fun handleShare(i: Intent?) {
        actions.removeAllViews()
        if (!LanAccess.granted(this)) {
            lens.state = LensView.State.IDLE
            statusView.text = getString(R.string.lan_why)
            detailView.visibility = View.GONE
            actions.addView(Ui.action(this, getString(R.string.share_open_app), null, lit = true) {
                startActivity(Intent(this, MainActivity::class.java))
                finish()
            })
            actions.addView(Ui.action(this, getString(R.string.close), null, chevron = false) { finish() })
            return
        }
        val text = i?.getStringExtra(Intent.EXTRA_TEXT)
        val subject = i?.getStringExtra(Intent.EXTRA_SUBJECT)?.takeIf { it.isNotBlank() && it != text }
        val url = LinkRouter.extractUrl(text)
        if (url == null) {
            lens.state = LensView.State.IDLE
            statusView.text = getString(R.string.share_no_link)
            detailView.visibility = View.GONE
            actions.addView(Ui.action(this, getString(R.string.close), null, chevron = false) { finish() })
            return
        }
        detailView.visibility = View.VISIBLE
        detailView.text = url
        val yt = LinkRouter.parseYouTube(url)
        statusView.text = getString(if (yt != null) R.string.share_sending_yt else R.string.share_sending_web)
        lens.state = LensView.State.BUSY

        Thread({
            if (yt != null) sendYouTube(url, subject) else sendBrowser(url)
        }, "share-link").apply { isDaemon = true; start() }
    }

    private fun resolveTarget(): Pair<String, Triple<String, Int, String>?>? {
        val last = Prefs.lastDevice
        val pairedKey = last?.takeIf { Prefs.remoteFor(it) != null } ?: Prefs.anyRemote()?.first
        val pairing = pairedKey?.let { Prefs.remoteFor(it) }
        val connectedHost = RemoteHub.client?.takeIf { it.isOpen }?.host
        val discHost = (pairedKey?.let { Discovery.get(it)?.host }
            ?: Discovery.list().firstOrNull { it.luxmips && it.host != null }?.host)
        val rawHost = connectedHost ?: discHost ?: pairing?.first ?: Prefs.manualHosts.firstOrNull() ?: "luxmips.local"
        val resolved = resolveHost(rawHost) ?: return null
        return resolved to pairing
    }

    private fun resolveHost(host: String): String? {
        if (!host.endsWith(".local", true)) return host
        Discovery.list().firstOrNull { it.mdnsHost.equals(host, true) && it.host != null }?.host?.let { return it }
        try {
            val ni = NetworkInterface.getNetworkInterfaces().toList().firstOrNull {
                it.isUp && !it.isLoopback && (it.name.startsWith("wlan") || it.name.startsWith("eth")) &&
                    it.inetAddresses.toList().any { a -> a is Inet4Address }
            }
            Mdns.discover(listOf(host), 1500, ni).addresses[host.lowercase()]?.hostAddress?.let { return it }
        } catch (e: Exception) {
            Log.i(TAG, "mdns $host: ${e.message}")
        }
        return try {
            InetAddress.getAllByName(host).firstOrNull { it is Inet4Address }?.hostAddress
        } catch (_: Exception) {
            null
        }
    }

    private fun sendYouTube(url: String, title: String?) {
        val target = resolveTarget()
        if (target == null) {
            finishState(false, getString(R.string.share_no_projector), openApp = true)
            return
        }
        val (host, pairing) = target
        try {
            val res = YouTubeClient(host).play(url, title)
            if (res.ok) {
                finishState(true, getString(R.string.share_sent_yt), showRemote = pairing != null)
            } else {
                Log.w(TAG, "luxyoutube refused: ${res.error}")
                finishState(false, getString(R.string.share_yt_failed))
            }
        } catch (e: Exception) {
            Log.w(TAG, "luxyoutube $host: ${e.message}")
            finishState(false, getString(R.string.share_yt_unreachable))
        }
    }

    private fun sendBrowser(url: String) {
        val existing = RemoteHub.client?.takeIf { it.isOpen }
        if (existing != null) {
            try {
                existing.openUrlAwait(url)
                finishState(true, getString(R.string.share_sent_web), showRemote = true)
            } catch (e: Exception) {
                Log.w(TAG, "open url failed: ${e.message}")
                finishState(false, getString(R.string.share_web_failed))
            }
            return
        }
        val key = Prefs.lastDevice?.takeIf { Prefs.remoteFor(it) != null } ?: Prefs.anyRemote()?.first
        val pairing = key?.let { Prefs.remoteFor(it) }
        if (pairing == null) {
            finishState(false, getString(R.string.share_pair_first), openApp = true)
            return
        }
        val host = resolveHost(pairing.first)
        if (host == null) {
            finishState(false, getString(R.string.share_no_projector))
            return
        }
        val c = LuxRemoteClient(host, pairing.second, pairing.third, object : LuxRemoteClient.Listener {})
        try {
            c.connect(6000)
            c.openUrlAwait(url, 10_000)
            finishState(true, getString(R.string.share_sent_web), showRemote = true)
        } catch (_: LuxRemoteClient.Denied) {
            finishState(false, getString(R.string.unpaired_msg), openApp = true)
        } catch (e: Exception) {
            Log.w(TAG, "remote open $host: ${e.message}")
            finishState(false, getString(R.string.share_web_failed))
        } finally {
            c.close()
        }
    }

    private fun finishState(ok: Boolean, message: String, showRemote: Boolean = false, openApp: Boolean = false) {
        runOnUiThread {
            if (isFinishing) return@runOnUiThread
            lens.state = if (ok) LensView.State.READY else LensView.State.IDLE
            statusView.text = message
            statusView.setTextColor(if (ok) Ui.INK else Ui.DIM)
            actions.removeAllViews()
            if (showRemote) {
                val k = Prefs.lastDevice?.takeIf { Prefs.remoteFor(it) != null } ?: Prefs.anyRemote()?.first
                if (k != null) {
                    actions.addView(Ui.action(this, getString(R.string.remote), getString(R.string.remote_sub), lit = true) {
                        Prefs.lastDevice = k
                        RemoteHub.use(k)
                        startActivity(Intent(this, RemoteActivity::class.java))
                        finish()
                    })
                }
            }
            if (openApp) {
                actions.addView(Ui.action(this, getString(R.string.share_open_app), null, lit = true) {
                    startActivity(Intent(this, MainActivity::class.java))
                    finish()
                })
            }
            actions.addView(Ui.action(this, getString(R.string.close), null, lit = !showRemote && !openApp, chevron = false) { finish() })
        }
    }
}
