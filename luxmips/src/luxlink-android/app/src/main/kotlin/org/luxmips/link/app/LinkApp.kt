// SPDX-License-Identifier: GPL-2.0-only
// The application object (logging, notification channels, our activities on screen) and Prefs,
// the stored settings and per-projector memory.
package org.luxmips.link.app

import org.luxmips.link.R
import android.app.Activity
import android.app.Application
import android.app.NotificationChannel
import android.app.NotificationManager
import android.content.Context
import android.content.SharedPreferences
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import org.luxmips.link.select.Transport
import org.luxmips.link.util.Log

class LinkApp : Application() {
    companion object {
        lateinit var app: LinkApp; private set
        val main = Handler(Looper.getMainLooper())
        const val CHANNEL_CAST = "cast"
        const val CHANNEL_BUBBLE = "bubble2"
        /** Activities of ours on screen now (the bubble hides while one is). */
        @Volatile var started = 0; private set
        val startedListeners = java.util.concurrent.CopyOnWriteArrayList<(Int) -> Unit>()
    }

    override fun onCreate() {
        super.onCreate()
        app = this
        Log.sink = Log.Sink { level, tag, msg ->
            when (level) {
                'E' -> android.util.Log.e("LuxLink/$tag", msg)
                'W' -> android.util.Log.w("LuxLink/$tag", msg)
                'D' -> android.util.Log.d("LuxLink/$tag", msg)
                else -> android.util.Log.i("LuxLink/$tag", msg)
            }
        }
        Prefs.init(this)
        Prefs.restoreVolumeIfNeeded(this)
        registerActivityLifecycleCallbacks(object : ActivityLifecycleCallbacks {
            override fun onActivityStarted(a: Activity) { started++; startedListeners.forEach { it(started) } }
            override fun onActivityStopped(a: Activity) { started--; startedListeners.forEach { it(started) } }
            override fun onActivityCreated(a: Activity, b: Bundle?) {}
            override fun onActivityResumed(a: Activity) {}
            override fun onActivityPaused(a: Activity) {}
            override fun onActivitySaveInstanceState(a: Activity, b: Bundle) {}
            override fun onActivityDestroyed(a: Activity) {}
        })
        if (Build.VERSION.SDK_INT >= 26) getSystemService(NotificationManager::class.java).deleteNotificationChannel("bubble")
        channels()
    }

    /** A new app language renames the channels in the system's notification settings too. */
    override fun onConfigurationChanged(newConfig: android.content.res.Configuration) {
        super.onConfigurationChanged(newConfig)
        channels()
    }

    private fun channels() {
        if (Build.VERSION.SDK_INT < 26) return
        val nm = getSystemService(NotificationManager::class.java)
        nm.createNotificationChannel(NotificationChannel(CHANNEL_CAST, getString(R.string.channel_cast), NotificationManager.IMPORTANCE_LOW))
        // LOW, not MIN: a minimised notification sits folded at the bottom of the shade, and its
        // Hide action is one of the ways to remove the mini remote.
        nm.createNotificationChannel(NotificationChannel(CHANNEL_BUBBLE, getString(R.string.channel_bubble), NotificationManager.IMPORTANCE_LOW))
    }
}

/** Settings and per-projector memory (pairing tokens, transport overrides). */
object Prefs {
    private lateinit var p: SharedPreferences

    fun init(c: Context) { p = c.getSharedPreferences("luxlink", Context.MODE_PRIVATE) }

    // ---------------------------------------------------------------- casting
    fun asked(what: String) = p.getBoolean("asked_$what", false)
    fun markAsked(what: String) = p.edit().putBoolean("asked_$what", true).apply()
    var bitrateKbps: Int get() = p.getInt("bitrate", 8000); set(v) = p.edit().putInt("bitrate", v).apply()
    /** Quality chosen from the network while casting (default), or capped by [bitrateKbps]. */
    var bitrateAuto: Boolean get() = p.getBoolean("bitrate_auto", true); set(v) = p.edit().putBoolean("bitrate_auto", v).apply()
    var fps: Int get() = p.getInt("fps", 60); set(v) = p.edit().putInt("fps", v).apply()
    /** "aac", "lpcm" or "off". */
    var audio: String get() = p.getString("audio", "aac")!!; set(v) = p.edit().putString("audio", v).apply()
    var highProfile: Boolean get() = p.getBoolean("high", true); set(v) = p.edit().putBoolean("high", v).apply()
    var mutePhone: Boolean get() = p.getBoolean("mute_phone", true); set(v) = p.edit().putBoolean("mute_phone", v).apply()
    var autoConfirm: Boolean get() = p.getBoolean("auto_confirm", true); set(v) = p.edit().putBoolean("auto_confirm", v).apply()
    var adaptive: Boolean get() = p.getBoolean("adaptive", true); set(v) = p.edit().putBoolean("adaptive", v).apply()

    var lanAsked: Boolean get() = p.getBoolean("lan_asked", false); set(v) = p.edit().putBoolean("lan_asked", v).apply()

    /** "system" (default: the phone's language, English for one the app lacks) or a LuxMenu code (LuxLang.CODES). */
    var lang: String get() = p.getString("lang", "system")!!; set(v) = p.edit().putString("lang", v).putBoolean("lang_chosen", true).apply()
    val langChosen: Boolean get() = p.getBoolean("lang_chosen", false)

    // ---------------------------------------------------------------- remote
    var airSpeed: Int get() = p.getInt("air_speed", 16); set(v) = p.edit().putInt("air_speed", v).apply()
    var airSmooth: Int get() = p.getInt("air_smooth", 50); set(v) = p.edit().putInt("air_smooth", v).apply()
    /** Air mouse stabilisation: "off", "light" (default) or "strong". */
    var airStab: String get() = p.getString("air_stab", "light")!!; set(v) = p.edit().putString("air_stab", v).apply()
    var airMode: String get() = p.getString("air_mode", "laser")!!; set(v) = p.edit().putString("air_mode", v).apply()
    var airLatch: Boolean get() = p.getBoolean("air_latch", false); set(v) = p.edit().putBoolean("air_latch", v).apply()
    var touchSpeed: Int get() = p.getInt("touch_speed", 16); set(v) = p.edit().putInt("touch_speed", v).apply()
    var volumeKeys: Boolean get() = p.getBoolean("volume_keys", true); set(v) = p.edit().putBoolean("volume_keys", v).apply()
    var haptics: Boolean get() = p.getBoolean("haptics", true); set(v) = p.edit().putBoolean("haptics", v).apply()
    var typeLive: Boolean get() = p.getBoolean("type_live", true); set(v) = p.edit().putBoolean("type_live", v).apply()

    // ---------------------------------------------------------------- devices
    var lastDevice: String? get() = p.getString("last_device", null); set(v) = p.edit().putString("last_device", v).apply()
    val manualHosts: Set<String> get() = p.getStringSet("manual_hosts", emptySet())!!
    fun addManualHost(h: String) = p.edit().putStringSet("manual_hosts", manualHosts + h).apply()
    fun removeManualHost(h: String) = p.edit().putStringSet("manual_hosts", manualHosts - h).apply()

    /** Pairing for a projector's remote, by its stable name (mDNS) or address. Value: "host|port|token". */
    fun remoteFor(key: String): Triple<String, Int, String>? = p.getString("remote:$key", null)?.split('|')?.takeIf { it.size == 3 }
        ?.let { Triple(it[0], it[1].toIntOrNull() ?: 8320, it[2]) }
    fun saveRemote(key: String, host: String, port: Int, token: String) = p.edit().putString("remote:$key", "$host|$port|$token").apply()
    fun forgetRemote(key: String) = p.edit().remove("remote:$key").apply()
    fun anyRemote(): Pair<String, Triple<String, Int, String>>? = p.all.keys.filter { it.startsWith("remote:") }
        .firstNotNullOfOrNull { k -> remoteFor(k.removePrefix("remote:"))?.let { k.removePrefix("remote:") to it } }
    fun remoteKeys(): List<String> = p.all.keys.filter { it.startsWith("remote:") }.map { it.removePrefix("remote:") }

    fun override(key: String): Transport? = Transport.of(p.getString("transport:$key", null))
    fun setOverride(key: String, t: Transport?) = p.edit().apply { if (t == null) remove("transport:$key") else putString("transport:$key", t.id) }.apply()

    /** A LuxMIPS projector's Wi-Fi Direct address, by device key (see Discovery.put). */
    fun p2pMacFor(key: String): String? = p.getString("p2pmac:$key", null)
    fun setP2pMac(key: String, mac: String) = p.edit().putString("p2pmac:$key", mac.lowercase()).apply()

    // ---------------------------------------------------------------- the phone's own volume while casting
    fun saveVolume(v: Int) = p.edit().putInt("saved_volume", v).apply()
    fun restoreVolumeIfNeeded(c: Context) {
        val v = p.getInt("saved_volume", -1)
        if (v < 0) return
        try {
            val am = c.getSystemService(Context.AUDIO_SERVICE) as android.media.AudioManager
            am.adjustStreamVolume(android.media.AudioManager.STREAM_MUSIC, android.media.AudioManager.ADJUST_UNMUTE, 0)
            am.setStreamVolume(android.media.AudioManager.STREAM_MUSIC, v, 0)
        } catch (_: Exception) { }
        p.edit().remove("saved_volume").apply()
    }
    fun clearSavedVolume() = p.edit().remove("saved_volume").apply()
}
