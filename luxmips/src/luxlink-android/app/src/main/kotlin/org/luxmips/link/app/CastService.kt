// SPDX-License-Identifier: GPL-2.0-only
// The running cast: its state for the UI (CastState) and the foreground service that streams.
package org.luxmips.link.app

import org.luxmips.link.R
import android.app.Notification
import android.app.PendingIntent
import android.app.Service
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.ServiceInfo
import android.content.res.Configuration
import android.location.LocationManager
import android.media.AudioManager
import android.media.projection.MediaProjection
import android.media.projection.MediaProjectionManager
import android.net.wifi.WifiManager
import android.os.Build
import android.os.IBinder
import android.os.PowerManager
import android.view.Surface
import android.view.WindowManager
import org.luxmips.link.discovery.HcListener
import org.luxmips.link.hclink.HcLinkSender
import org.luxmips.link.hclink.HcSettings
import org.luxmips.link.hclink.HcSetv
import org.luxmips.link.select.Transport
import org.luxmips.link.util.Log
import org.luxmips.link.wfd.LuxMipsAssist
import org.luxmips.link.wfd.MiracastSender
import org.luxmips.link.wfd.WfdAudio
import org.luxmips.link.wfd.WfdChoice
import org.luxmips.link.wfd.WfdPrefs
import java.util.concurrent.CopyOnWriteArrayList

/** What the UI shows about the running cast. */
object CastState {
    fun interface Listener { fun onCast(s: Snapshot) }
    data class Snapshot(
        val active: Boolean, val device: String = "", val transport: Transport? = null, val status: String = "",
        val fps: Double = 0.0, val kbps: Int = 0, val latencyMs: Double = 0.0, val p95Ms: Double = 0.0,
        val audio: String = "", val error: String? = null,
    )
    private val listeners = CopyOnWriteArrayList<Listener>()
    @Volatile var now = Snapshot(false); private set
    fun add(l: Listener) { listeners.add(l); l.onCast(now) }
    fun remove(l: Listener) { listeners.remove(l) }
    fun set(s: Snapshot) { now = s; LinkApp.main.post { for (l in listeners) l.onCast(s) } }
}

/**
 * The cast itself, as a foreground service of type mediaProjection: the screen and the playback
 * sound go to one projector over the transport the selector (or the user) chose.
 */
class CastService : Service() {
    companion object {
        private const val TAG = "Cast"
        const val EXTRA_RESULT = "result"
        const val EXTRA_DATA = "data"
        const val EXTRA_DEVICE = "device"
        const val EXTRA_TRANSPORT = "transport"
        const val ACTION_STOP = "org.luxmips.link.STOP"
        private const val NOTE = 1

        fun stop(c: Context) = c.startService(Intent(c, CastService::class.java).setAction(ACTION_STOP))
    }

    private var projection: MediaProjection? = null
    private var encoder: ScreenEncoder? = null
    private var audio: AudioCapture? = null
    private var miracast: MiracastSender? = null
    private var hclink: HcLinkSender? = null
    @Volatile private var assist: LuxMipsAssist? = null
    private var p2p: P2p? = null
    private var wake: PowerManager.WakeLock? = null
    private var wifiLock: WifiManager.WifiLock? = null
    private var deviceName = ""
    private var transport: Transport? = null
    @Volatile private var ended = false
    private var landscape = false
    private var hcSetv: HcSetv? = null
    // Bitrate adaptation for Miracast: the only feedback is the sink's IDR requests after a loss.
    // The bitrate follows the network (AutoBitrate): the link rate, the sink's loss reports, the remote's round trip.
    private val auto = org.luxmips.link.util.AutoBitrate()
    private var bitrateTimer: Thread? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_STOP) { end("stopped"); return START_NOT_STICKY }
        if (projection != null) return START_NOT_STICKY            // one cast at a time
        val key = intent?.getStringExtra(EXTRA_DEVICE) ?: return START_NOT_STICKY.also { stopSelf() }
        startKey = key
        val dev = Discovery.get(key)
        deviceName = dev?.name ?: key
        transport = Transport.of(intent.getStringExtra(EXTRA_TRANSPORT))
        foreground(getString(R.string.cast_connecting, deviceName))
        val mpm = getSystemService(MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
        @Suppress("DEPRECATION")
        val data = if (Build.VERSION.SDK_INT >= 33) intent.getParcelableExtra(EXTRA_DATA, Intent::class.java) else intent.getParcelableExtra(EXTRA_DATA)
        val mp = try { mpm.getMediaProjection(intent.getIntExtra(EXTRA_RESULT, 0), data!!) } catch (e: Exception) {
            Log.e(TAG, "projection", e); null
        }
        if (mp == null) { end(getString(R.string.cast_no_permission)); return START_NOT_STICKY }
        projection = mp
        mp.registerCallback(object : MediaProjection.Callback() {
            override fun onStop() { end(getString(R.string.cast_stopped_by_android)) }
        }, LinkApp.main)
        // Wi-Fi Direct: the low-latency Wi-Fi lock waits until the group is up (see wifiLock)
        locks(true, wifi = transport != Transport.MIRACAST_P2P && transport != Transport.HCLINK_P2P)
        if (Prefs.mutePhone && Prefs.audio != "off") mutePhone(true)
        landscape = isLandscape()
        state(getString(R.string.cast_connecting, deviceName))
        val d = dev
        Thread({
            try {
                when (transport) {
                    Transport.MIRACAST_LAN -> startMiracast(d?.host ?: key, lan = true)
                    Transport.MIRACAST_P2P -> startMiracastP2p(d?.p2pMac ?: error("no Wi-Fi Direct address"), d.luxmips, d.host)
                    Transport.HCLINK_LAN -> startHcLink(d?.host ?: key)
                    Transport.HCLINK_P2P -> startHcLinkP2p(d?.p2pMac ?: error("no Wi-Fi Direct address"), d.hclinkP2pName ?: d.name)
                    null -> end("no transport")
                }
            } catch (e: Exception) {
                Log.e(TAG, "start", e)
                end(e.message ?: e.toString())
            }
        }, "cast-start").start()
        return START_NOT_STICKY
    }

    // ---------------------------------------------------------------- Miracast
    private fun startMiracast(host: String, lan: Boolean) {
        val pr = projection ?: return
        val audioMode = when (Prefs.audio) { "lpcm" -> WfdAudio.LPCM; "off" -> WfdAudio.NONE; else -> WfdAudio.AAC }
        val wantAudio = Build.VERSION.SDK_INT >= 29 && audioMode != WfdAudio.NONE
        // A LuxMIPS projector: open its Miracast app and press OK through the paired remote
        // (on Wi-Fi Direct, startMiracastP2p has done both already).
        val a = if (lan) luxAssist(host) else assist
        assist = a
        if (lan && a != null && !a.ensureSink()) {
            state(getString(R.string.cast_open_miracast))
        }
        auto.manualCap = if (Prefs.bitrateAuto) 0 else Prefs.bitrateKbps * 1000
        auto.link(linkMbps(), System.currentTimeMillis(), first = true)
        Log.i(TAG, "bitrate start ${auto.rate / 1000} kbit/s, link ${linkMbps()} Mbit/s, cap ${auto.cap / 1000}")
        val prefs = WfdPrefs(1280, 720, Prefs.fps, Prefs.highProfile, if (wantAudio) audioMode else WfdAudio.NONE)
        lateinit var s: MiracastSender
        s = MiracastSender(MiracastSender.Config(if (lan) host else null, Build.MODEL.take(40).ifEmpty { "LuxLink" }, prefs,
            bindAddress = if (lan) null else p2p?.localAddress(), acceptTimeoutMs = if (lan) 45_000 else 60_000,
            tellAddress = lan && Discovery.get(intentKey())?.luxmips == true), object : MiracastSender.Events {
            override fun onStatus(status: MiracastSender.Status, detail: String) {
                when (status) {
                    MiracastSender.Status.ASKING -> {
                        state(getString(R.string.cast_asking))
                        a?.confirm { s.choice != null }
                    }
                    MiracastSender.Status.NEGOTIATING -> state(getString(R.string.cast_negotiating))
                    MiracastSender.Status.PLAYING -> state(getString(R.string.cast_playing, deviceName))
                    else -> {}
                }
            }
            override fun onFormat(choice: WfdChoice): WfdChoice =
                if (ScreenEncoder.pickEncoder(choice.mode.width, choice.mode.height) == null) choice.copy(profile = 1) else choice
            override fun onStartMedia(choice: WfdChoice) {
                val plan = ScreenEncoder.Plan(choice.mode.width, choice.mode.height, choice.mode.fps, auto.rate, 2f, choice.highProfile)
                val enc = encoder ?: ScreenEncoder(pr, resources.displayMetrics.densityDpi, object : ScreenEncoder.Sink {
                    override fun onFrame(au: ByteArray, ptsUs: Long, key: Boolean) = s.sendVideo(au, ptsUs, key)
                }).also { encoder = it }
                enc.onWindow = { w -> stats(w.fps, w.kbps.toInt(), w.latencyP50Ms, w.p95Ms, choice.audio.name) }
                startBitrateTimer()
                enc.start(plan)
                enc.requestKeyFrame()
                if (wantAudio && choice.audio != WfdAudio.NONE && audio == null) {
                    audio = AudioCapture(pr, if (choice.audio == WfdAudio.LPCM) AudioCapture.Mode.PCM_BE else AudioCapture.Mode.AAC) { b, n, pts ->
                        s.sendAudio(if (n == b.size) b else b.copyOf(n), pts)
                    }.also { it.start() }
                }
            }
            override fun onIdrRequest() {
                encoder?.requestKeyFrame()
                auto.loss(System.currentTimeMillis()); encoder?.setBitrate(auto.rate)
                Log.i(TAG, "loss: bitrate ${auto.rate / 1000} kbit/s")
            }
            override fun onEnd(reason: String) { end(reason) }
        })
        miracast = s
        s.start()
    }

    /** The Wi-Fi link rate in Mbit/s as the phone sees it (0 if unknown). */
    private fun linkMbps(): Int = try {
        val cm = getSystemService(CONNECTIVITY_SERVICE) as android.net.ConnectivityManager
        val caps = cm.getNetworkCapabilities(cm.activeNetwork)
        val tx = if (Build.VERSION.SDK_INT >= 31) (caps?.transportInfo as? android.net.wifi.WifiInfo)?.txLinkSpeedMbps ?: 0 else 0
        when {
            tx > 0 -> tx
            caps != null && caps.linkUpstreamBandwidthKbps > 0 -> caps.linkUpstreamBandwidthKbps / 1000
            else -> @Suppress("DEPRECATION") (applicationContext.getSystemService(WIFI_SERVICE) as WifiManager).connectionInfo.linkSpeed
        }
    } catch (e: Exception) { 0 }

    /** Once a second: the link rate, the remote's round trip, and a step up when the network is calm. */
    private fun startBitrateTimer() {
        if (bitrateTimer != null) return
        bitrateTimer = Thread({
            var seq = RemoteHub.rttSeq
            try {
                while (!ended) {
                    Thread.sleep(1000)
                    val now = System.currentTimeMillis()
                    auto.link(linkMbps(), now)
                    if (RemoteHub.rttSeq != seq) { seq = RemoteHub.rttSeq; RemoteHub.rttMs.takeIf { it > 0 }?.let { auto.rtt(it, now) } }
                    if (auto.tick(now)) { encoder?.setBitrate(auto.rate); Log.i(TAG, "bitrate ${auto.rate / 1000} kbit/s (cap ${auto.cap / 1000})") }
                }
            } catch (_: InterruptedException) { }
        }, "cast-bitrate").apply { isDaemon = true; start() }
    }

    private fun startMiracastP2p(mac: String, luxmips: Boolean, host: String?) {
        if (needLocation()) error(getString(R.string.cast_p2p_location))
        // A LuxMIPS projector this phone also reaches over the network: its paired remote opens Miracast
        // (the projector listens for Wi-Fi Direct only while that app runs) and presses OK when it asks.
        val a = if (luxmips && host != null) luxAssist(host) else null
        assist = a
        if (a != null && !a.ensureSink()) Log.i(TAG, "Miracast is not open on the projector; searching anyway")
        val p = P2p(this).also { p2p = it }
        if (!p.open()) error(getString(R.string.cast_no_p2p))
        state(getString(R.string.cast_p2p_connecting))
        // luxmiracast becomes group owner itself (its group shares its Wi-Fi channel): ask for client.
        // Its question comes with our connection request; OK is harmless on its other screens.
        p.connect(mac, if (luxmips) 0 else -1) {
            a?.confirm(tries = 8, firstMs = 1000, everyMs = 1500, onlyWhileSink = true) { p.isConnected }
        } ?: error(getString(R.string.cast_p2p_failed))
        wifiLock()
        startMiracast("", lan = false)
    }

    // ---------------------------------------------------------------- HiChip
    private fun startHcLink(host: String) {
        val pr = projection ?: return
        lateinit var s: HcLinkSender
        s = HcLinkSender(HcLinkSender.Config(host), object : HcLinkSender.Events {
            // "connected", "ready" (then onDevice says Showing), "ended" (then onEnd): protocol words, not shown
            override fun onStatus(status: String) { if (status == "connected") state(getString(R.string.cast_negotiating)) }
            override fun onDevice(setv: HcSetv) {
                hcSetv = setv
                state(getString(R.string.cast_playing, deviceName))
                startHcEncoder(s, pr)
                if (setv.audio && Build.VERSION.SDK_INT >= 29 && Prefs.audio != "off" && audio == null)
                    audio = AudioCapture(pr, AudioCapture.Mode.PCM_LE, chunkMs = 20) { b, n, _ -> s.sendAudio(b, n) }.also { it.start() }
            }
            override fun onCongestion(newBitrate: Int) { encoder?.requestKeyFrame(); encoder?.setBitrate(newBitrate) }
            override fun onBitrate(bitrate: Int) { encoder?.setBitrate(bitrate) }
            override fun onResume() = startHcEncoder(s, pr)
            override fun onStopCapture() { encoder?.release(); encoder = null }
            override fun onSettings(s: HcSettings) {}
            override fun onEnd(reason: String) = end(reason)
        })
        hclink = s
        s.start()
    }

    private fun startHcEncoder(s: HcLinkSender, pr: MediaProjection) {
        val v = hcSetv ?: return
        val (w, h) = v.size(landscape)
        val metrics = resources.displayMetrics
        s.sendSinf(landscape, w, h, metrics.widthPixels, metrics.heightPixels)
        val plan = ScreenEncoder.Plan(w, h, minOf(60, v.fpsOrDefault), s.bitrate.takeIf { it > 0 } ?: v.bitrateOrDefault, 2f, high = true,
            cbr = v.rateControl)
        val enc = encoder ?: ScreenEncoder(pr, metrics.densityDpi, object : ScreenEncoder.Sink {
            override fun onConfig(csd: ByteArray) = s.sendVideo(csd, key = false, codecConfig = true)
            override fun onFrame(au: ByteArray, ptsUs: Long, key: Boolean) = s.sendVideo(au, key, codecConfig = false)
        }).also { encoder = it }
        enc.onWindow = { wnd -> stats(wnd.fps, wnd.kbps.toInt(), wnd.latencyP50Ms, wnd.p95Ms, if (v.audio) "PCM" else "") }
        enc.start(plan)
        enc.requestKeyFrame()
    }

    private fun startHcLinkP2p(mac: String, name: String) {
        if (needLocation()) error(getString(R.string.cast_p2p_location))
        val p = P2p(this).also { p2p = it }
        if (!p.open()) error(getString(R.string.cast_no_p2p))
        state(getString(R.string.cast_p2p_connecting))
        p.connect(mac, 15) ?: error(getString(R.string.cast_p2p_failed))
        wifiLock()
        // The receiver announces itself on the group; find it by the name its QR code gave.
        val wm = applicationContext.getSystemService(WIFI_SERVICE) as WifiManager
        val lock = wm.createMulticastLock("luxlink-hclink").apply { setReferenceCounted(false); acquire() }
        val host = try {
            HcListener(p.groupInterface()).use { l -> l.collect(10_000).firstOrNull { it.deviceName == name }?.host }
        } finally { lock.release() }
        startHcLink(host ?: error(getString(R.string.cast_hc_not_found, name)))
    }

    // ---------------------------------------------------------------- service plumbing
    private var startKey: String? = null
    private fun intentKey() = startKey ?: ""

    override fun onConfigurationChanged(newConfig: Configuration) {
        super.onConfigurationChanged(newConfig)
        val l = isLandscape()
        if (l != landscape) {
            landscape = l
            // HiChip receivers expect a new SINF and encoder per orientation; Miracast keeps 1280x720
            // and Android letterboxes the rotated screen into it.
            val s = hclink
            val pr = projection
            if (s != null && pr != null && hcSetv != null) Thread { startHcEncoder(s, pr) }.start()
        }
    }

    private fun isLandscape(): Boolean {
        @Suppress("DEPRECATION")
        val r = (getSystemService(WINDOW_SERVICE) as WindowManager).defaultDisplay.rotation
        return r == Surface.ROTATION_90 || r == Surface.ROTATION_270
    }

    private fun state(status: String) {
        CastState.set(CastState.now.copy(active = true, device = deviceName, transport = transport, status = status, error = null))
        updateNotification(status)
    }

    @Volatile private var chipText: String? = null

    private fun stats(fps: Double, kbps: Int, lat: Double, p95: Double, audio: String) {
        chipText = deviceName.take(10)           // the status bar chip says where the screen is
        CastState.set(CastState.now.copy(active = true, fps = fps, kbps = kbps, latencyMs = lat, p95Ms = p95, audio = audio))
        updateNotification(getString(R.string.cast_playing, deviceName))
    }

    private fun notification(text: String): Notification {
        val stop = PendingIntent.getService(this, 1, Intent(this, CastService::class.java).setAction(ACTION_STOP), PendingIntent.FLAG_IMMUTABLE)
        val open = PendingIntent.getActivity(this, 2, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE)
        val b = Notification.Builder(this, LinkApp.CHANNEL_CAST)
            .setSmallIcon(R.drawable.ic_cast)
            .setContentTitle(getString(R.string.cast_title, deviceName))
            .setContentText(text)
            .setContentIntent(open)
            .setOngoing(true)
            .setCategory(Notification.CATEGORY_STATUS)
            .setColor(getColor(R.color.amber))
            .addAction(Notification.Action.Builder(null, getString(R.string.stop), stop).build())
        if (Build.VERSION.SDK_INT >= 36) {
            // Android 16 Live Updates: ask for the status-bar chip, with the frame rate as its text.
            b.extras.putBoolean("android.requestPromotedOngoing", true)
            chipText?.let { b.setShortCriticalText(it) }
        }
        return b.build()
    }

    private fun foreground(text: String) {
        if (Build.VERSION.SDK_INT >= 29) startForeground(NOTE, notification(text), ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION)
        else startForeground(NOTE, notification(text))
    }

    private var lastNote = 0L
    private fun updateNotification(text: String) {
        val now = System.currentTimeMillis()
        if (now - lastNote < 1000 || ended) return
        lastNote = now
        getSystemService(android.app.NotificationManager::class.java).notify(NOTE, notification(text))
    }

    private fun locks(on: Boolean, wifi: Boolean = true) {
        if (on) {
            wake = (getSystemService(POWER_SERVICE) as PowerManager).newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "luxlink:cast").apply { acquire(6 * 3600_000L) }
            if (wifi) wifiLock()
        } else {
            wake?.let { if (it.isHeld) it.release() }
            wifiLock?.let { if (it.isHeld) it.release() }
            wake = null; wifiLock = null
        }
    }

    /**
     * Keeps Wi-Fi out of power save while streaming. Low-latency mode also stops the radio from leaving
     * its channel, so a Wi-Fi Direct search under it finds nothing (Android phone, Android 17: 0 peers
     * in 24 s, Settings without the lock 5 s): take it only once the group is up.
     */
    private fun wifiLock() {
        if (wifiLock?.isHeld == true) return
        val wm = applicationContext.getSystemService(WIFI_SERVICE) as WifiManager
        @Suppress("DEPRECATION")
        val mode = if (Build.VERSION.SDK_INT >= 29) WifiManager.WIFI_MODE_FULL_LOW_LATENCY else WifiManager.WIFI_MODE_FULL_HIGH_PERF
        wifiLock = wm.createWifiLock(mode, "luxlink:cast").apply { acquire() }
    }

    /** The helper that opens Miracast on a LuxMIPS projector and presses OK, through its paired remote if we have one. */
    private fun luxAssist(host: String): LuxMipsAssist {
        val remoteKey = Discovery.get(intentKey())?.let { it.mdnsHost ?: it.key } ?: host
        if (Prefs.autoConfirm && Prefs.remoteFor(remoteKey) != null) {
            RemoteHub.use(remoteKey)
            val t = System.currentTimeMillis()
            while (!RemoteHub.ready && System.currentTimeMillis() - t < 4000) Thread.sleep(100)
        }
        return LuxMipsAssist(host, RemoteHub.client.takeIf { Prefs.autoConfirm })
    }

    /** Android 8-12 find no Wi-Fi Direct peers while Location is off; the permission alone is not enough. */
    private fun needLocation(): Boolean {
        if (Build.VERSION.SDK_INT >= 33) return false
        val lm = getSystemService(LOCATION_SERVICE) as LocationManager
        return if (Build.VERSION.SDK_INT >= 28) !lm.isLocationEnabled
        else !lm.isProviderEnabled(LocationManager.NETWORK_PROVIDER) && !lm.isProviderEnabled(LocationManager.GPS_PROVIDER)
    }

    /**
     * "Mute the phone" while casting. The phone's media stream is muted (its level kept for afterwards), and
     * it has to stay muted: Android unmutes it on the first volume-up press. So the volume keys are watched;
     * on a LuxMIPS projector they set its volume through the paired remote (both scales step about 2.7 dB),
     * and the phone is muted again at once. Playback capture is not affected: Android records the remote
     * submix at full level whatever the phone's volume.
     */
    private fun mutePhone(on: Boolean) {
        val am = getSystemService(AUDIO_SERVICE) as AudioManager
        try {
            if (on) {
                Prefs.saveVolume(am.getStreamVolume(AudioManager.STREAM_MUSIC))
                silence(am)
                watchVolumeKeys(am)
            } else {
                volumeKeys?.let { try { unregisterReceiver(it) } catch (_: Exception) { } }
                volumeKeys = null
                Prefs.restoreVolumeIfNeeded(this)
            }
        } catch (e: Exception) { Log.w(TAG, "volume: $e") }
    }

    private var volumeKeys: BroadcastReceiver? = null
    private val volumeIo = java.util.concurrent.Executors.newSingleThreadExecutor()

    private fun silence(am: AudioManager) {
        if (am.isStreamMute(AudioManager.STREAM_MUSIC)) return
        am.adjustStreamVolume(AudioManager.STREAM_MUSIC, AudioManager.ADJUST_MUTE, 0)
        // a phone that does not mute the stream: level 0 instead (the volume keys then only raise it)
        if (!am.isStreamMute(AudioManager.STREAM_MUSIC)) am.setStreamVolume(AudioManager.STREAM_MUSIC, 0, 0)
    }

    private fun watchVolumeKeys(am: AudioManager) {
        val r = object : BroadcastReceiver() {
            override fun onReceive(c: Context, i: Intent) {
                // hidden but long-standing extras of these two system broadcasts
                if (i.getIntExtra("android.media.EXTRA_VOLUME_STREAM_TYPE", -1) != AudioManager.STREAM_MUSIC) return
                if (i.action == "android.media.VOLUME_CHANGED_ACTION") {
                    val step = i.getIntExtra("android.media.EXTRA_VOLUME_STREAM_VALUE", 0) -
                        i.getIntExtra("android.media.EXTRA_PREV_VOLUME_STREAM_VALUE", 0)
                    // A key press moves the level by exactly one step; bigger jumps come from the system's
                    // volume dialog restoring its last level on a muted stream (seen on a Pixel 10, Android 17).
                    val a = assist
                    if ((step == 1 || step == -1) && a != null) volumeIo.execute { a.volumeStep(step) }   // network: never on the main thread
                }
                // Android announces the new level before it unmutes the stream: mute again once it has
                silence(am)
                LinkApp.main.postDelayed({ if (volumeKeys != null) silence(am) }, 80)
            }
        }
        val f = IntentFilter().apply {
            addAction("android.media.VOLUME_CHANGED_ACTION")
            addAction("android.media.STREAM_MUTE_CHANGED_ACTION")
        }
        if (Build.VERSION.SDK_INT >= 33) registerReceiver(r, f, RECEIVER_NOT_EXPORTED) else registerReceiver(r, f)
        volumeKeys = r
    }

    @Synchronized private fun end(reason: String) {
        if (ended) return
        ended = true
        bitrateTimer?.interrupt()
        Log.i(TAG, "cast ended: $reason")
        Thread {
            miracast?.stop()
            hclink?.close()
            audio?.stop()
            encoder?.release()
            try { projection?.stop() } catch (_: Exception) { }
            assist?.cleanup()
            p2p?.close(removeGroup = true)
            LinkApp.main.post {
                mutePhone(false)
                locks(false)
                CastState.set(CastState.Snapshot(false, deviceName, transport, reason, error = humanReason(reason)))
                if (Build.VERSION.SDK_INT >= 24) stopForeground(STOP_FOREGROUND_REMOVE) else @Suppress("DEPRECATION") stopForeground(true)
                stopSelf()
            }
        }.start()
    }

    /** What went wrong, in the user's words (null: a normal end). */
    private fun humanReason(r: String): String? {
        val l = r.lowercase()
        return when {
            r == "stopped" || l.contains("session ended") || l.contains("ended the session") || l.contains("teardown") || l.contains("closed by us") || l.contains("closed the connection") -> null
            l.contains("stopped answering") || l.contains("connection lost") || l.contains("keep-alive") ->
                getString(R.string.err_lost)
            r == "no transport" -> getString(R.string.no_transport)
            l.contains("refused") || l.contains("unreachable") || l.contains("timed out") && !l.contains("did not") || l.contains("no route") ->
                getString(R.string.err_no_receiver)
            l.contains("did not connect") -> getString(R.string.err_not_accepted)
            l.contains("setv") -> getString(R.string.err_hichip)
            else -> if (r.startsWith(getString(R.string.cast_no_permission)) || r == getString(R.string.cast_stopped_by_android)) r
                    else getString(R.string.err_other).also { Log.i(TAG, "cast ended: $r") }
        }
    }

    override fun onDestroy() {
        if (!ended) end("destroyed")
        super.onDestroy()
    }
}
