// SPDX-License-Identifier: GPL-2.0-only
// Cast controls outside the app's screens: the quick-settings tile and the floating mini remote.
package org.luxmips.link.app

import android.annotation.SuppressLint
import android.app.Notification
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.graphics.PixelFormat
import android.graphics.RadialGradient
import android.graphics.Shader
import android.os.Build
import android.os.IBinder
import android.provider.Settings
import android.service.quicksettings.Tile
import android.service.quicksettings.TileService
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.WindowManager
import org.luxmips.link.R
import org.luxmips.link.remote.Dev
import org.luxmips.link.remote.Keys
import org.luxmips.link.select.TransportSelector
import kotlin.math.hypot

/** Quick-settings tile: cast to the last projector (its best transport), or stop the cast. */
class CastTileService : TileService(), CastState.Listener {
    override fun onStartListening() { CastState.add(this) }
    override fun onStopListening() { CastState.remove(this) }

    override fun onCast(s: CastState.Snapshot) {
        val t = qsTile ?: return
        t.state = if (s.active) Tile.STATE_ACTIVE else Tile.STATE_INACTIVE
        if (Build.VERSION.SDK_INT >= 29) t.subtitle = if (s.active) s.device else Prefs.lastDevice?.removeSuffix(".local")
        t.updateTile()
    }

    @SuppressLint("StartActivityAndCollapseDeprecated")
    override fun onClick() {
        if (CastState.now.active) { CastService.stop(this); return }
        val key = Prefs.lastDevice
        val d = key?.let { k -> Discovery.list().firstOrNull { it.key == k || it.mdnsHost == k } }
        val i = if (d != null && Prefs.remoteFor(key) != null) {
            val best = TransportSelector.best(d, Discovery.situation(this, key), Prefs.override(key))
            if (best != null) Intent(this, CastStartActivity::class.java).putExtra(CastService.EXTRA_DEVICE, d.key)
                .putExtra(CastService.EXTRA_TRANSPORT, best.transport.id) else Intent(this, MainActivity::class.java)
        } else Intent(this, MainActivity::class.java)
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
        if (Build.VERSION.SDK_INT >= 34) startActivityAndCollapse(PendingIntent.getActivity(this, 0, i, PendingIntent.FLAG_IMMUTABLE))
        else @Suppress("DEPRECATION") startActivityAndCollapse(i)
    }
}

/**
 * The mini remote over other apps. It exists only after the user asked for it (Remote › More ›
 * Mini remote), it hides while one of our own screens is open, and it goes away by any of: its
 * own close mark, dragging it onto the close target at the bottom, a tap on its notification or
 * its Hide action, closing the remote, or swiping the app away (stopWithTask).
 *
 * Drawn as the projector draws things: a dark strip with a hairline, chevrons and OK as light.
 */
class BubbleService : Service() {
    companion object {
        const val ACTION_HIDE = "org.luxmips.link.BUBBLE_HIDE"
        private const val NOTE = 2
        @Volatile var showing = false; private set
    }

    private var wm: WindowManager? = null
    private var strip: View? = null
    private var target: View? = null
    private var lp: WindowManager.LayoutParams? = null
    private val onStarted: (Int) -> Unit = { n -> LinkApp.main.post { strip?.visibility = if (n > 0) View.GONE else View.VISIBLE } }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent?.action == ACTION_HIDE) { stopSelf(); return START_NOT_STICKY }
        if (strip != null) return START_NOT_STICKY
        if (!Settings.canDrawOverlays(this)) { stopSelf(); return START_NOT_STICKY }
        Prefs.lastDevice?.let { RemoteHub.use(it) }
        RemoteHub.retain()
        val w = getSystemService(WINDOW_SERVICE) as WindowManager
        wm = w
        val v = Strip(this)
        val p = WindowManager.LayoutParams(Ui.dp(this, 64f).toInt(), WindowManager.LayoutParams.WRAP_CONTENT,
            if (Build.VERSION.SDK_INT >= 26) WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY else @Suppress("DEPRECATION") WindowManager.LayoutParams.TYPE_PHONE,
            WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE, PixelFormat.TRANSLUCENT).apply {
            gravity = Gravity.TOP or Gravity.END; y = Ui.dp(this@BubbleService, 180f).toInt(); x = Ui.dp(this@BubbleService, 8f).toInt()
            title = getString(R.string.bubble_note)
        }
        lp = p
        w.addView(v, p)
        strip = v
        v.visibility = if (LinkApp.started > 0) View.GONE else View.VISIBLE
        LinkApp.startedListeners.add(onStarted)
        showing = true
        notifyShown()
        return START_NOT_STICKY
    }

    private fun notifyShown() {
        val hide = PendingIntent.getService(this, 3, Intent(this, BubbleService::class.java).setAction(ACTION_HIDE), PendingIntent.FLAG_IMMUTABLE)
        val n = Notification.Builder(this, LinkApp.CHANNEL_BUBBLE)
            .setSmallIcon(R.drawable.ic_cast)
            .setContentTitle(getString(R.string.bubble_note))
            .setContentText(getString(R.string.bubble_note_sub))
            .setOngoing(true)
            .setContentIntent(hide)
            .addAction(Notification.Action.Builder(null, getString(R.string.hide), hide).build())
            .build()
        try { getSystemService(NotificationManager::class.java).notify(NOTE, n) } catch (_: SecurityException) { }
    }

    /** Swiping the app away from Recents removes the strip too. */
    override fun onTaskRemoved(rootIntent: Intent?) { stopSelf(); super.onTaskRemoved(rootIntent) }

    override fun onDestroy() {
        LinkApp.startedListeners.remove(onStarted)
        RemoteHub.release()
        try { strip?.let { wm?.removeView(it) } } catch (_: Exception) { }
        try { target?.let { wm?.removeView(it) } } catch (_: Exception) { }
        strip = null; target = null; showing = false
        getSystemService(NotificationManager::class.java).cancel(NOTE)
        super.onDestroy()
    }

    // ---------------------------------------------------------------- the close target while dragging
    private fun showTarget(on: Boolean) {
        val w = wm ?: return
        if (on && target == null) {
            val t = Target(this)
            val s = Ui.dp(this, 88f).toInt()
            w.addView(t, WindowManager.LayoutParams(s, s,
                if (Build.VERSION.SDK_INT >= 26) WindowManager.LayoutParams.TYPE_APPLICATION_OVERLAY else @Suppress("DEPRECATION") WindowManager.LayoutParams.TYPE_PHONE,
                WindowManager.LayoutParams.FLAG_NOT_FOCUSABLE or WindowManager.LayoutParams.FLAG_NOT_TOUCHABLE, PixelFormat.TRANSLUCENT).apply {
                gravity = Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL; y = Ui.dp(this@BubbleService, 56f).toInt(); title = "LuxLink close target"
            })
            target = t
        } else if (!on && target != null) {
            try { w.removeView(target) } catch (_: Exception) { }
            target = null
        }
    }

    private fun overTarget(rawX: Float, rawY: Float): Boolean {
        val t = target ?: return false
        val loc = IntArray(2); t.getLocationOnScreen(loc)
        return hypot(rawX - (loc[0] + t.width / 2f), rawY - (loc[1] + t.height / 2f)) < t.width * 0.75f
    }

    private class Target(c: Context) : View(c) {
        var hot = false; set(v) { field = v; invalidate() }
        val p = Paint(Paint.ANTI_ALIAS_FLAG)
        override fun onDraw(cv: Canvas) {
            val cx = width / 2f; val cy = height / 2f; val r = width * 0.36f
            p.style = Paint.Style.FILL; p.color = 0xE6050403.toInt(); cv.drawCircle(cx, cy, r, p)
            p.style = Paint.Style.STROKE; p.strokeWidth = Ui.dp(context, 2f); p.color = if (hot) Ui.CAST else Ui.LUX
            cv.drawCircle(cx, cy, r, p)
            val k = r * 0.38f
            cv.drawLine(cx - k, cy - k, cx + k, cy + k, p); cv.drawLine(cx + k, cy - k, cx - k, cy + k, p)
        }
    }

    // ---------------------------------------------------------------- the strip
    /**
     * Top: the lens (drag it; drop it on the target below to close). Then ▲, OK, ▼, Back, the
     * volume steps, and the close mark at the bottom. Each zone is 52 dp high.
     */
    @SuppressLint("ClickableViewAccessibility", "ViewConstructor")
    private inner class Strip(c: Context) : View(c) {
        private val zones = listOf("drag", "up", "ok", "down", "back", "vol+", "vol-", "close")
        private val zh = Ui.dp(c, 52f)
        private val p = Paint(Paint.ANTI_ALIAS_FLAG)
        private val path = Path()
        private var pressed = -1
        private var sx = 0f; private var sy = 0f; private var ox = 0; private var oy = 0; private var dragging = false

        init { contentDescription = c.getString(R.string.bubble_note) }

        override fun onMeasure(w: Int, h: Int) = setMeasuredDimension(Ui.dp(context, 64f).toInt(), (zh * zones.size).toInt())

        override fun onDraw(cv: Canvas) {
            val d = Ui.dp(context, 1f)
            p.style = Paint.Style.FILL; p.color = 0xEB050403.toInt()
            val r = width / 2f
            cv.drawRoundRect(0f, 0f, width.toFloat(), height.toFloat(), r, r, p)
            p.style = Paint.Style.STROKE; p.strokeWidth = d; p.color = Ui.LINE
            cv.drawRoundRect(d, d, width - d, height - d, r, r, p)
            val cx = width / 2f
            for ((i, z) in zones.withIndex()) {
                val cy = zh * i + zh / 2
                val on = i == pressed
                if (on && z != "drag") {
                    p.style = Paint.Style.FILL
                    p.shader = RadialGradient(cx, cy, zh * 0.6f, 0x40F5A63C, 0x00F5A63C, Shader.TileMode.CLAMP)
                    cv.drawCircle(cx, cy, zh * 0.6f, p); p.shader = null
                }
                p.style = Paint.Style.STROKE; p.strokeWidth = 2f * d; p.strokeCap = Paint.Cap.ROUND; p.strokeJoin = Paint.Join.ROUND
                p.color = if (on) Ui.AMBER else Ui.DIM
                when (z) {
                    "drag" -> {
                        p.color = if (dragging) Ui.AMBER else Ui.LUX; p.strokeWidth = 2.2f * d; cv.drawCircle(cx, cy, 12 * d, p)
                        p.strokeWidth = 1.2f * d; cv.drawCircle(cx, cy, 6.5f * d, p)
                    }
                    "up" -> { path.chevron(cx, cy, 7 * d, 0); cv.drawPath(path, p) }
                    "down" -> { path.chevron(cx, cy, 7 * d, 1); cv.drawPath(path, p) }
                    // Back as an arrow, not a word: the strip has no room for the Russian word, and an arrow needs no translation
                    "back" -> {
                        val k = 6 * d
                        cv.drawLine(cx - k, cy, cx + k, cy, p); cv.drawLine(cx - k, cy, cx - k * 0.4f, cy - k * 0.6f, p)
                        cv.drawLine(cx - k, cy, cx - k * 0.4f, cy + k * 0.6f, p)
                    }
                    "ok", "vol+", "vol-" -> {
                        p.style = Paint.Style.FILL; p.typeface = Ui.semi(context); p.textAlign = Paint.Align.CENTER; p.letterSpacing = 0.08f
                        p.textSize = 14f * d
                        p.color = if (on) Ui.INK else if (z == "ok") Ui.LUX else Ui.DIM
                        val t = when (z) { "ok" -> "OK"; "vol+" -> "+"; else -> "−" }
                        cv.drawText(t, cx, cy + p.textSize * 0.36f, p)
                    }
                    "close" -> {
                        p.color = if (on) Ui.CAST else Ui.MUTE; val k = 5.5f * d
                        cv.drawLine(cx - k, cy - k, cx + k, cy + k, p); cv.drawLine(cx + k, cy - k, cx - k, cy + k, p)
                    }
                }
                if (i in 1 until zones.size - 1 && (z == "back" || z == "vol+" || z == "close")) {
                    p.style = Paint.Style.STROKE; p.strokeWidth = d; p.color = Ui.LINE
                    cv.drawLine(cx - 12 * d, zh * i, cx + 12 * d, zh * i, p)
                }
            }
        }

        override fun onTouchEvent(e: MotionEvent): Boolean {
            val z = (e.y / zh).toInt().coerceIn(0, zones.size - 1)
            val l = lp ?: return true
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    pressed = z; sx = e.rawX; sy = e.rawY; ox = l.x; oy = l.y; dragging = false
                    Ui.tick(this); invalidate()
                }
                MotionEvent.ACTION_MOVE -> if (pressed == 0) {
                    if (!dragging && hypot(e.rawX - sx, e.rawY - sy) > Ui.dp(context, 8f)) { dragging = true; showTarget(true); invalidate() }
                    if (dragging) {
                        l.x = ox - (e.rawX - sx).toInt(); l.y = oy + (e.rawY - sy).toInt()
                        try { wm?.updateViewLayout(this, l) } catch (_: Exception) { }
                        (target as? Target)?.hot = overTarget(e.rawX, e.rawY)
                    }
                }
                MotionEvent.ACTION_UP -> {
                    val was = pressed
                    pressed = -1; invalidate()
                    if (dragging) {
                        dragging = false
                        val close = overTarget(e.rawX, e.rawY)
                        showTarget(false)
                        if (close) { Ui.tick(this, true); stopSelf() }
                        return true
                    }
                    if (was == z) when (zones[z]) {
                        "up" -> RemoteHub.send { it.tap(Dev.REMOTE, Keys.UP) }
                        "ok" -> RemoteHub.send { it.tap(Dev.REMOTE, Keys.OK) }
                        "down" -> RemoteHub.send { it.tap(Dev.REMOTE, Keys.DOWN) }
                        "back" -> RemoteHub.send { it.tap(Dev.REMOTE, Keys.BACK) }
                        "vol+" -> RemoteHub.send { it.volumeStep(1) }
                        "vol-" -> RemoteHub.send { it.volumeStep(-1) }
                        "close" -> stopSelf()
                    }
                }
                MotionEvent.ACTION_CANCEL -> { pressed = -1; if (dragging) { dragging = false; showTarget(false) }; invalidate() }
            }
            return true
        }
    }
}
