// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.content.Intent
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.ImageDecoder
import android.graphics.Paint
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.provider.OpenableColumns
import android.provider.Settings
import android.text.Editable
import android.text.TextWatcher
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowManager
import android.view.inputmethod.EditorInfo
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import org.luxmips.link.R
import org.luxmips.link.air.AirMouse
import org.luxmips.link.app.Ui.T
import org.luxmips.link.app.Ui.dp
import org.luxmips.link.remote.Dev
import org.luxmips.link.remote.Keys
import org.luxmips.link.remote.LiveTyper
import org.luxmips.link.remote.LuxLang
import org.luxmips.link.remote.RemoteApp
import org.luxmips.link.remote.RemoteState
import java.io.ByteArrayInputStream
import java.util.Locale

/** The phone remote: every function of the projector's web remote, and a real air mouse. */
class RemoteActivity : BaseActivity(), RemoteHub.Listener, KeySink {
    private val pageIds = listOf("remote", "type", "touch", "air", "apps")
    private val colors = listOf(Ui.LUX, Ui.TERM, Ui.MEDIA, Ui.CAST, Ui.APPS)
    private lateinit var status: TextView
    private lateinit var frontRow: LinearLayout
    private lateinit var front: TextView
    private lateinit var tabs: TabStrip
    private lateinit var pages: FrameLayout
    private val pageViews = HashMap<String, View>()
    private var current = "remote"
    private lateinit var level: LevelView
    private lateinit var levelText: TextView
    private lateinit var np: LinearLayout
    private lateinit var npText: TextView
    private lateinit var appsBox: LinearLayout
    private lateinit var untyped: TextView
    private lateinit var airInfo: TextView
    private lateinit var clutch: ClutchView
    private lateinit var air: AirController
    private var state: RemoteState? = null
    private var volTimer: Runnable? = null
    private val typer = LiveTyper(object : LiveTyper.Output {
        override fun tap(code: Int) = RemoteHub.send { it.tap(Dev.KEYBOARD, code) }
        override fun text(s: String) = RemoteHub.send { it.text(s) }
    })
    private var suppressWatcher = false

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        air = AirController(this) { a -> runOnUiThread { airUi(a) } }
        Pointer.apply(air.air)
        air.air.mode = if (Prefs.airMode == "pointer") AirMouse.Mode.POINTER else AirMouse.Mode.LASER
        val root = Ui.col(this).apply { setPadding(dp(22), dp(14), dp(22), 0) }
        val head = Ui.row(this)
        head.addView(Ui.text(this, Prefs.lastDevice?.removeSuffix(".local") ?: "luxmips", T.TITLE), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        status = Ui.text(this, "", T.SMALL, Ui.MUTE).apply {
            setPaddingRelative(dp(16), dp(12), 0, dp(12)); minHeight = dp(48); gravity = Gravity.CENTER_VERTICAL
            setOnClickListener { RemoteHub.reconnectNow() }
        }
        head.addView(status)
        root.addView(head)
        frontRow = Ui.row(this).apply { visibility = View.GONE }
        front = Ui.text(this, "", T.SMALL, Ui.DIM)
        frontRow.addView(front, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        frontRow.addView(Ui.text(this, getString(R.string.close_app), T.SMALL, Ui.LUX, semiBold = true).apply {
            setPaddingRelative(dp(16), dp(10), 0, dp(10)); setOnClickListener { Ui.tick(it); RemoteHub.send { r -> r.closeFront() } }
        })
        root.addView(frontRow)
        pages = FrameLayout(this)
        root.addView(pages, Ui.lp(h = 0, weight = 1f))
        pageViews["remote"] = remotePage()
        pageViews["type"] = typePage()
        pageViews["touch"] = touchPage()
        pageViews["air"] = airPage()
        pageViews["apps"] = appsPage()
        for (v in pageViews.values) pages.addView(v)
        tabs = TabStrip(this, listOf(R.string.tab_remote, R.string.tab_type, R.string.tab_touch, R.string.tab_air, R.string.tab_apps).map { getString(it) }, colors) { show(pageIds[it]) }
        root.addView(tabs)
        val top = Ui.constrained(this, root, if (wide) 1000 else 600)
        setContentView(top)
        Ui.edgeToEdge(this, top)
        show("remote")
    }

    /** A tablet or a wide window held sideways: the remote in two columns, the other pages in one readable column. */
    private val wide by lazy { resources.configuration.let { it.screenWidthDp >= 840 && it.screenWidthDp > it.screenHeightDp } }

    private fun page(content: View, scroll: Boolean = true, full: Boolean = false): View {
        val c = if (wide && !full) Ui.MaxWidth(this, 600).apply {
            addView(content, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, if (scroll) ViewGroup.LayoutParams.WRAP_CONTENT else ViewGroup.LayoutParams.MATCH_PARENT))
        } else content
        return if (scroll) Ui.scroller(this, c).apply { isFillViewport = true; visibility = View.GONE }
        else c.apply { visibility = View.GONE }
    }

    private fun show(t: String) {
        current = t
        for ((k, v) in pageViews) v.visibility = if (k == t) View.VISIBLE else View.GONE
        tabs.current = pageIds.indexOf(t)
        air.listen(t == "air")
        if (t != "air") air.cancel()
        if (t == "apps") RemoteHub.send { it.requestApps() }
    }

    // ---------------------------------------------------------------- KeySink
    override fun down(d: Dev, code: Int) = RemoteHub.send { it.keyDown(d, code) }
    override fun up(d: Dev, code: Int) = RemoteHub.send { it.keyUp(d, code) }
    override fun tap(d: Dev, code: Int) = RemoteHub.send { it.tap(d, code) }

    private fun key(name: String, label: String?, d: Dev, code: Int) = Ui.legend(this, name, label, { down(d, code) }, { up(d, code) })

    private fun keysRow(vararg v: View): LinearLayout = Ui.row(this, Gravity.TOP).apply {
        for ((i, x) in v.withIndex()) addView(x, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f, start = if (i == 0) 0 else dp(8)))
    }

    private fun remotePage(): View {
        val c = Ui.col(this).apply { setPadding(0, dp(10), 0, dp(24)) }
        val pad = PadView(this, this)
        if (!wide) c.addView(pad, Ui.lp(bottom = dp(18)))
        // INPUT: a tap is the key; held 0.7 s it closes what is open and goes home (as on the web remote).
        var fired = false
        val fire = Runnable { fired = true; Ui.buzz(this, 30); RemoteHub.send { it.home() }; toast(getString(R.string.closing)) }
        val input = Ui.legend(this, "INPUT", getString(R.string.k_source), { fired = false; c.postDelayed(fire, 700) },
            { c.removeCallbacks(fire); if (!fired) tap(Dev.REMOTE, Keys.SOURCE) })
        c.addView(keysRow(key("BACK", getString(R.string.k_back), Dev.REMOTE, Keys.BACK), input,
            key("PLAY", getString(R.string.k_play), Dev.REMOTE, Keys.PLAY), key("MENU", getString(R.string.k_menu), Dev.REMOTE, Keys.MENU)))
        c.addView(keysRow(key("HOME", getString(R.string.k_home), Dev.REMOTE, Keys.HOME), key("SET", getString(R.string.k_settings), Dev.REMOTE, Keys.SETTINGS),
            key("POWER", getString(R.string.k_power), Dev.REMOTE, Keys.POWER)), Ui.lp(top = dp(14)))
        // Volume: the projector's own level (31 steps; the tick is 0 dB), not VOL keys.
        val vh = Ui.row(this)
        vh.addView(Ui.text(this, getString(R.string.volume), T.LIST, Ui.INK), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        levelText = Ui.text(this, "", T.LIST, Ui.LUX)
        vh.addView(levelText)
        c.addView(vh, Ui.lp(top = dp(28)))
        level = LevelView(this, 0, 30, 25) { l -> scheduleVolume(l) }
        c.addView(level, Ui.lp(top = dp(4)))
        c.addView(keysRow(Ui.legend(this, "−", null, { RemoteHub.send { it.volumeStep(-1) } }, {}).apply { contentDescription = getString(R.string.a11y_vol_down) },
            Ui.legend(this, "MUTE", getString(R.string.mute), { RemoteHub.send { it.mute(!(state?.muted ?: false)) } }, {}),
            Ui.legend(this, "+", null, { RemoteHub.send { it.volumeStep(1) } }, {}).apply { contentDescription = getString(R.string.a11y_vol_up) }), Ui.lp(top = dp(6)))
        // Now playing (an estimate: luxplay has no status interface).
        np = Ui.col(this).apply { visibility = View.GONE }
        np.addView(Ui.group(this, getString(R.string.now_playing)))
        npText = Ui.text(this, "", T.ROW)
        np.addView(npText, Ui.lp(top = dp(4), bottom = dp(10)))
        np.addView(keysRow(Ui.legend(this, "−60", null, { RemoteHub.send { it.seek(-60) } }, {}), Ui.legend(this, "−10", null, { RemoteHub.send { it.seek(-10) } }, {}),
            Ui.legend(this, "PAUSE", "❙❙", { RemoteHub.send { it.pause() } }, {}).apply { contentDescription = getString(R.string.k_pause) }, Ui.legend(this, "+10", null, { RemoteHub.send { it.seek(10) } }, {}),
            Ui.legend(this, "+60", null, { RemoteHub.send { it.seek(60) } }, {}), Ui.legend(this, "STOP", "■", { RemoteHub.send { it.stopMedia() } }, {}).apply { contentDescription = getString(R.string.stop) }))
        c.addView(np)
        c.addView(Ui.text(this, getString(R.string.volume_keys_hint), T.SMALL, Ui.MUTE), Ui.lp(top = dp(22)))
        if (!wide) return page(c)
        val two = Ui.row(this, Gravity.TOP)
        two.addView(pad, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f, top = dp(10), end = dp(40)))
        two.addView(c, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        return page(two, full = true)
    }

    private fun scheduleVolume(l: Int) {
        volTimer?.let { level.removeCallbacks(it) }
        val r = Runnable { RemoteHub.send { it.volume(l) } }
        volTimer = r
        level.postDelayed(r, 60)
    }

    private fun typePage(): View {
        val c = Ui.col(this).apply { setPadding(0, dp(14), 0, dp(24)) }
        c.addView(Ui.segments(this, listOf(getString(R.string.type_live) to "live", getString(R.string.type_line) to "line"), if (Prefs.typeLive) "live" else "line") { v ->
            Prefs.typeLive = v == "live"; typer.reset(); suppressWatcher = true; field.setText(""); suppressWatcher = false
            field.hint = getString(if (Prefs.typeLive) R.string.type_hint_live else R.string.type_hint_line)
        })
        field.hint = getString(if (Prefs.typeLive) R.string.type_hint_live else R.string.type_hint_line)
        field.setLines(3); field.gravity = Gravity.TOP; field.imeOptions = EditorInfo.IME_FLAG_NO_EXTRACT_UI
        field.inputType = android.text.InputType.TYPE_CLASS_TEXT or android.text.InputType.TYPE_TEXT_FLAG_MULTI_LINE
        field.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {}
            override fun afterTextChanged(s: Editable?) {
                if (suppressWatcher || !Prefs.typeLive) return
                typer.sync(s.toString())
                showUntyped()
                if (s != null && s.length > 400) { suppressWatcher = true; s.clear(); typer.reset(); suppressWatcher = false }
            }
        })
        field.setOnKeyListener { _, code, ev ->
            if (ev.action == KeyEvent.ACTION_DOWN && code == KeyEvent.KEYCODE_DEL && field.text.isEmpty()) { tap(Dev.KEYBOARD, Keys.BACKSPACE); true }
            else if (ev.action == KeyEvent.ACTION_DOWN && code == KeyEvent.KEYCODE_ENTER && !Prefs.typeLive) { sendLine(); true } else false
        }
        c.addView(field, Ui.lp(top = dp(6)))
        untyped = Ui.text(this, "", T.SMALL, Ui.MUTE)
        c.addView(untyped, Ui.lp(top = dp(6)))
        c.addView(Ui.action(this, getString(R.string.send_line), null) { sendLine() })
        c.addView(keysRow(key("ESC", null, Dev.KEYBOARD, Keys.ESC), key("TAB", null, Dev.KEYBOARD, Keys.TAB),
            key("↑", null, Dev.KEYBOARD, Keys.K_UP), key("⌫", null, Dev.KEYBOARD, Keys.BACKSPACE)), Ui.lp(top = dp(18)))
        c.addView(keysRow(key("←", null, Dev.KEYBOARD, Keys.K_LEFT), key("↓", null, Dev.KEYBOARD, Keys.K_DOWN),
            key("→", null, Dev.KEYBOARD, Keys.K_RIGHT), key("ENTER", null, Dev.KEYBOARD, Keys.ENTER)), Ui.lp(top = dp(10)))
        c.addView(keysRow(key("HOME", null, Dev.KEYBOARD, Keys.K_HOME), key("END", null, Dev.KEYBOARD, Keys.K_END),
            key("SPACE", null, Dev.KEYBOARD, Keys.SPACE)), Ui.lp(top = dp(10)))
        fun chord(n: String, mods: List<Int>, k: Int) = Ui.legend(this, n, null, { RemoteHub.send { it.combo(mods, k) } }, {})
        c.addView(keysRow(chord("CTRL+C", listOf(Keys.CTRL), 46), chord("CTRL+D", listOf(Keys.CTRL), 32),
            chord("CTRL+Z", listOf(Keys.CTRL), 44), chord("ALT+TAB", listOf(Keys.ALT), Keys.TAB)), Ui.lp(top = dp(10)))
        return page(c)
    }

    private val field by lazy { Ui.field(this, "") }

    private fun sendLine() { RemoteHub.send { it.text(field.text.toString().replace('\n', ' ') + "\n") }; field.setText("") }

    private fun showUntyped() {
        val u = typer.untyped
        untyped.text = if (u.isNotEmpty()) getString(R.string.untyped, u.takeLast(12)) else ""
    }

    private fun touchPage(): View {
        val c = Ui.col(this).apply { setPadding(0, dp(14), 0, dp(16)) }
        val pad = TouchpadView(this, this, { dx, dy -> RemoteHub.send { it.move(dx, dy) } }, { v -> RemoteHub.send { it.wheel(v) } })
        pad.speed = Prefs.touchSpeed
        c.addView(pad, Ui.lp(h = 0, weight = 1f))
        c.addView(keysRow(key("L", getString(R.string.m_left), Dev.MOUSE, Keys.BTN_LEFT), key("M", getString(R.string.m_middle), Dev.MOUSE, Keys.BTN_MIDDLE),
            key("R", getString(R.string.m_right), Dev.MOUSE, Keys.BTN_RIGHT)), Ui.lp(top = dp(12)))
        c.addView(slider(getString(R.string.touch_speed), 4, 40, Prefs.touchSpeed) { v -> Prefs.touchSpeed = v; pad.speed = v }, Ui.lp(top = dp(10)))
        c.addView(Ui.text(this, getString(R.string.touch_hint), T.SMALL, Ui.MUTE), Ui.lp(top = dp(4)))
        return page(c, scroll = false)
    }

    private fun slider(label: String, min: Int, max: Int, value: Int, onChange: (Int) -> Unit): View {
        val c = Ui.col(this)
        val r = Ui.row(this)
        r.addView(Ui.text(this, label, T.LIST, Ui.INK), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        val v = Ui.text(this, value.toString(), T.LIST, Ui.LUX)
        r.addView(v)
        c.addView(r)
        c.addView(LevelView(this, min, max) { x -> v.text = x.toString(); onChange(x) }.apply { level = value })
        return c
    }

    private fun airPage(): View {
        // Wide and sideways: the pad on the left, its settings on the right, so nothing sits below
        // the pad (a swipe over the pad is a press, not a scroll).
        val left = Ui.col(this).apply { setPadding(0, dp(14), 0, dp(24)) }
        val c = if (wide) Ui.col(this).apply { setPadding(0, dp(14), 0, dp(24)) } else left
        left.addView(Ui.segments(this, listOf(getString(R.string.air_laser) to "laser", getString(R.string.air_pointer) to "pointer"), Prefs.airMode) { v ->
            Prefs.airMode = v; air.air.mode = if (v == "pointer") AirMouse.Mode.POINTER else AirMouse.Mode.LASER; clutchLabel()
            mouseKeys.visibility = if (v == "pointer") View.VISIBLE else View.GONE
            airUi(air.air)
        })
        clutch = ClutchView(this) { down, t ->
            if (!air.available) { toast(getString(R.string.air_no_sensor)); return@ClutchView }
            if (t < 0) air.cancel() else air.press(down, Prefs.airLatch)
            // at once for the finger; airUi then follows the air mouse's real state
            if (down && Prefs.airLatch) clutch.active = !clutch.active else if (!Prefs.airLatch) clutch.active = down
            clutchLabel()
        }
        left.addView(clutch, Ui.lp(top = dp(10)))
        airInfo = Ui.text(this, "", T.SMALL, Ui.MUTE).apply { gravity = Gravity.CENTER }
        left.addView(airInfo, Ui.lp(top = dp(2)))
        // Mouse mode: the buttons (a quick tap on the pad also clicks left); held, they drag.
        mouseKeys = keysRow(key("L", getString(R.string.m_left), Dev.MOUSE, Keys.BTN_LEFT),
            key("R", getString(R.string.m_right), Dev.MOUSE, Keys.BTN_RIGHT))
        mouseKeys.visibility = if (air.air.mode == AirMouse.Mode.POINTER) View.VISIBLE else View.GONE
        left.addView(mouseKeys, Ui.lp(top = dp(8)))
        c.addView(Ui.action(this, getString(R.string.recenter), null) { air.recenter(); toast(getString(R.string.recentered)) }, Ui.lp(top = dp(10)))
        val latch = Ui.action(this, getString(R.string.air_latch), null, value = onOff(Prefs.airLatch), chevron = false, valueColor = if (Prefs.airLatch) Ui.LUX else Ui.MUTE) {}
        latch.setOnClickListener { Ui.tick(it); Prefs.airLatch = !Prefs.airLatch; Ui.setActionValue(latch, onOff(Prefs.airLatch), if (Prefs.airLatch) Ui.LUX else Ui.MUTE); air.cancel(); clutch.active = false; clutchLabel() }
        c.addView(latch)
        c.addView(Ui.action(this, getString(R.string.ptr_title), getString(R.string.ptr_open_sub)) {
            startActivity(Intent(this, PointerSettingsActivity::class.java))
        }, Ui.lp(top = dp(6)))
        c.addView(Ui.text(this, getString(R.string.air_hint), T.SMALL, Ui.MUTE), Ui.lp(top = dp(12)))
        clutchLabel()
        if (!wide) return page(c)
        val two = Ui.row(this, Gravity.TOP)
        two.addView(left, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1.2f, end = dp(40)))
        two.addView(c, Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        return page(two, full = true)
    }

    private fun stab(v: String) = when (v) { "off" -> AirMouse.Stabilization.OFF; "strong" -> AirMouse.Stabilization.STRONG; else -> AirMouse.Stabilization.LIGHT }

    private fun onOff(b: Boolean) = getString(if (b) R.string.on else R.string.off)

    private lateinit var mouseKeys: View

    private fun clutchLabel() {
        if (!::clutch.isInitialized) return
        val laser = air.air.mode == AirMouse.Mode.LASER
        clutch.arrow = !laser
        clutch.label = getString(when {
            clutch.active -> R.string.air_on
            Prefs.airLatch -> if (laser) R.string.air_tap_laser else R.string.air_tap_pointer
            else -> if (laser) R.string.air_hold_laser else R.string.air_hold_pointer
        })
        clutch.invalidate()
    }

    private var laserWhere = ""
    private fun airUi(a: AirMouse) {
        if (!::clutch.isInitialized) return
        // Redraw only on a change: the sensors report 30 times a second even while nothing moves,
        // and a view redrawn that often never lets the screen (or accessibility) go idle.
        if (clutch.active != air.engaged) { clutch.active = air.engaged; clutchLabel() }
        val x = a.lastX.coerceAtLeast(0); val y = a.lastY.coerceAtLeast(0)
        if (x != clutch.dotX || y != clutch.dotY) { clutch.dotX = x; clutch.dotY = y; clutch.invalidate() }
        val t = if (clutch.active) laserWhere else ""
        if (airInfo.text.toString() != t) airInfo.text = t
    }

    private fun appsPage(): View {
        val c = Ui.col(this).apply { setPadding(0, dp(10), 0, dp(24)) }
        appsBox = Ui.col(this)
        appsBox.addView(Ui.text(this, getString(R.string.apps_loading), T.LIST))
        c.addView(appsBox)
        c.addView(Ui.group(this, getString(R.string.send_to_wall)))
        c.addView(Ui.action(this, getString(R.string.send_photo), getString(R.string.send_photo_sub)) { pick("image/*", REQ_PHOTO) })
        c.addView(Ui.action(this, getString(R.string.send_video), getString(R.string.send_video_sub)) { pick("video/*", REQ_VIDEO) })
        c.addView(Ui.action(this, getString(R.string.play_link), getString(R.string.play_link_sub)) { playLink() })
        c.addView(Ui.action(this, getString(R.string.yt_code_row), getString(R.string.yt_code_sub)) { showYouTubeCode() })
        c.addView(Ui.group(this, getString(R.string.this_phone)))
        c.addView(Ui.action(this, getString(R.string.bubble_show), getString(R.string.bubble_show_sub)) { showBubble() })
        c.addView(Ui.action(this, getString(R.string.forget_projector), getString(R.string.forget_projector_sub)) {
            Prefs.lastDevice?.let { Prefs.forgetRemote(it) }
            RemoteHub.disconnect(); toast(getString(R.string.unpaired_this)); finish()
        })
        c.addView(Ui.action(this, getString(R.string.unpair_others), getString(R.string.unpair_others_sub)) {
            Ui.sheet(this, getString(R.string.unpair_others), getString(R.string.unpair_others_q)) { s, d ->
                s.addView(Ui.action(this, getString(R.string.unpair_others), null, lit = true, accent = Ui.CAST) { d.dismiss(); RemoteHub.send { it.unpairOthers() } }, Ui.lp(top = dp(10)))
                s.addView(Ui.action(this, getString(R.string.cancel), null, chevron = false) { d.dismiss() })
            }
        })
        return page(c)
    }

    /** The mini remote over other apps: only when asked for, and only with the system's permission. */
    private fun showBubble() {
        if (!Settings.canDrawOverlays(this)) {
            Ui.sheet(this, getString(R.string.bubble_show), getString(R.string.bubble_permission)) { s, d ->
                s.addView(Ui.action(this, getString(R.string.open_settings), null, lit = true) {
                    d.dismiss(); startActivity(Intent(Settings.ACTION_MANAGE_OVERLAY_PERMISSION, Uri.parse("package:$packageName")))
                }, Ui.lp(top = dp(10)))
                s.addView(Ui.action(this, getString(R.string.cancel), null, chevron = false) { d.dismiss() })
            }
            return
        }
        startService(Intent(this, BubbleService::class.java))
        toast(getString(R.string.bubble_shown))
    }

    private fun renderApps(apps: List<RemoteApp>) {
        appsBox.removeAllViews()
        if (apps.isEmpty()) appsBox.addView(Ui.text(this, getString(R.string.empty_apps), T.LIST), Ui.lp(top = dp(8)))
        // the projector's names in the app's language (LuxMenu's codes), else its English ones
        val lang = LuxLang.code(resources.configuration.locales[0])
        var cat = ""
        for (a in apps) {
            if (a.category != cat) { cat = a.category; appsBox.addView(Ui.group(this, catName(cat)).apply { if (appsBox.childCount == 0) setPadding(0, dp(8), 0, dp(2)) }) }
            val name = a.nameFor(lang)
            // luxremote keeps 159 bytes of a description: mark one that was cut there
            val sub = (if (!a.ok) getString(R.string.app_off) else a.commentFor(lang))
                .trim().let { if (it.toByteArray().size >= 157 && it.last() !in ".!?)»\"…") "$it…" else it }
            val r = Ui.action(this, name, sub.takeIf { it.isNotEmpty() }) { if (a.ok) { RemoteHub.send { it.launch(a.id) }; toast(getString(R.string.starting, name)) } }
            r.alpha = if (a.ok) 1f else 0.5f
            appsBox.addView(r)
        }
    }

    /** The menu's app categories (the Category= of .app files) in the app's language; any other one as sent. */
    private fun catName(c: String) = when (c) {
        "Games" -> getString(R.string.cat_games); "Apps" -> getString(R.string.cat_apps); "Phone & sound" -> getString(R.string.cat_phone_sound)
        "System" -> getString(R.string.cat_system); "Phone" -> getString(R.string.cat_phone); "Media" -> getString(R.string.cat_media); else -> c
    }

    /** A link to the projector: YouTube links go to luxyoutube, media links to DLNA, web pages to the browser. */
    private fun playLink() {
        val e = Ui.field(this, "https://…", uri = true)
        Ui.sheet(this, getString(R.string.play_link), getString(R.string.play_link_sub)) { s, d ->
            s.addView(e, Ui.lp(top = dp(6)))
            s.addView(Ui.action(this, getString(R.string.play), null, lit = true) {
                val url = org.luxmips.link.youtube.LinkRouter.extractUrl(e.text.toString())
                d.dismiss()
                val c = RemoteHub.client ?: return@action toast(getString(R.string.not_connected))
                if (url == null) return@action toast(getString(R.string.share_no_link))
                val isYt = org.luxmips.link.youtube.LinkRouter.parseYouTube(url) != null
                toast(if (isYt) getString(R.string.share_sending_yt) else getString(R.string.sending, url.substringAfterLast('/')))
                Thread {
                    try {
                        if (isYt) {
                            val r = org.luxmips.link.youtube.YouTubeClient(c.host).play(url)
                            toastUi(getString(if (r.ok) R.string.share_sent_yt else R.string.share_yt_failed))
                        } else {
                            org.luxmips.link.dlna.DlnaPush.push(c.host, url, c)
                            toastUi(getString(R.string.shown_on_wall))
                        }
                    } catch (x: Exception) { toastUi(getString(R.string.send_failed, x.message ?: "")) }
                }.start()
            }, Ui.lp(top = dp(12)))
            s.addView(Ui.action(this, getString(R.string.cancel), null, chevron = false) { d.dismiss() })
        }
    }

    /** Show the projector's 12-digit YouTube TV pairing code and receiver status. */
    private fun showYouTubeCode() {
        val c = RemoteHub.client ?: return toast(getString(R.string.not_connected))
        val codeView = Ui.monoText(this, "…", 26f, Ui.LUX)
        val infoView = Ui.text(this, getString(R.string.yt_code_loading), T.SMALL, Ui.DIM)
        Ui.sheet(this, getString(R.string.yt_code_row), getString(R.string.yt_code_hint)) { s, d ->
            s.addView(codeView, Ui.lp(top = dp(12)))
            s.addView(infoView, Ui.lp(top = dp(8), bottom = dp(12)))
            s.addView(Ui.action(this, getString(R.string.close), null, chevron = false) { d.dismiss() })
        }
        Thread {
            try {
                val yt = org.luxmips.link.youtube.YouTubeClient(c.host)
                var st = yt.state()
                if (st.code.isEmpty() && st.lounge == "ready") {
                    Thread.sleep(1200)
                    st = yt.state()
                }
                runOnUiThread {
                    if (isFinishing) return@runOnUiThread
                    codeView.text = st.code.ifEmpty { "—" }
                    infoView.text = when {
                        st.title.isNotEmpty() -> st.title
                        st.lounge == "ready" -> getString(R.string.yt_status_ready)
                        else -> getString(R.string.yt_status_offline)
                    }
                }
            } catch (_: Exception) {
                runOnUiThread {
                    if (isFinishing) return@runOnUiThread
                    codeView.text = "—"
                    infoView.text = getString(R.string.share_yt_unreachable)
                }
            }
        }.start()
    }

    // ---------------------------------------------------------------- photos and videos to the wall
    private fun pick(type: String, req: Int) {
        @Suppress("DEPRECATION")
        startActivityForResult(Intent(Intent.ACTION_GET_CONTENT).setType(type).addCategory(Intent.CATEGORY_OPENABLE), req)
    }

    @Deprecated("Activity result API without AndroidX")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        val uri = data?.data ?: return
        if (resultCode != RESULT_OK) return
        when (requestCode) {
            REQ_PHOTO -> Thread { sendPhoto(uri) }.start()
            REQ_VIDEO -> Thread { sendFile(uri, play = true) }.start()
        }
    }

    private fun nameAndSize(uri: Uri): Pair<String, Long> {
        contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME, OpenableColumns.SIZE), null, null, null)?.use { c ->
            if (c.moveToFirst()) return (c.getString(0) ?: "file") to c.getLong(1)
        }
        return "file" to -1
    }

    private fun sendFile(uri: Uri, play: Boolean) {
        val (name, size) = nameAndSize(uri)
        val c = RemoteHub.client ?: return toastUi(getString(R.string.not_connected))
        try {
            toastUi(getString(R.string.sending, name))
            val r = contentResolver.openInputStream(uri)!!.use { c.upload("file", name, size, play, it) }
            toastUi(getString(R.string.sent, (r["name"] as? String) ?: name))
        } catch (e: Exception) { toastUi(getString(R.string.send_failed, e.message ?: "")) }
    }

    /** Decoded and letterboxed here (any format the phone reads), shown on the wall, then the original saved. */
    private fun sendPhoto(uri: Uri) {
        val c = RemoteHub.client ?: return toastUi(getString(R.string.not_connected))
        try {
            val src: Bitmap = if (Build.VERSION.SDK_INT >= 28) ImageDecoder.decodeBitmap(ImageDecoder.createSource(contentResolver, uri)) { d, _, _ ->
                d.allocator = ImageDecoder.ALLOCATOR_SOFTWARE
            } else contentResolver.openInputStream(uri)!!.use { BitmapFactory.decodeStream(it) }
            val w = 1280; val h = 720
            val frame = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
            val cv = Canvas(frame)
            cv.drawColor(0xFF0C0E10.toInt())
            val k = minOf(w.toFloat() / src.width, h.toFloat() / src.height)
            val dw = (src.width * k).toInt(); val dh = (src.height * k).toInt()
            cv.drawBitmap(src, null, android.graphics.Rect((w - dw) / 2, (h - dh) / 2, (w + dw) / 2, (h + dh) / 2), Paint(Paint.FILTER_BITMAP_FLAG))
            val px = IntArray(w * h); frame.getPixels(px, 0, w, 0, 0, w, h)
            val rgb = ByteArray(w * h * 3)
            for (i in px.indices) { val p = px[i]; rgb[3 * i] = (p shr 16).toByte(); rgb[3 * i + 1] = (p shr 8).toByte(); rgb[3 * i + 2] = p.toByte() }
            c.upload("frame", "frame", rgb.size.toLong(), false, ByteArrayInputStream(rgb))
            toastUi(getString(R.string.shown_on_wall))
        } catch (e: Exception) { toastUi(getString(R.string.send_failed, e.message ?: "")) }
        sendFile(uri, play = false)
    }

    // ---------------------------------------------------------------- hardware keys
    override fun onKeyDown(keyCode: Int, event: KeyEvent): Boolean {
        if (Prefs.volumeKeys && (keyCode == KeyEvent.KEYCODE_VOLUME_UP || keyCode == KeyEvent.KEYCODE_VOLUME_DOWN)) {
            RemoteHub.send { it.volumeStep(if (keyCode == KeyEvent.KEYCODE_VOLUME_UP) 1 else -1) }
            if (event.repeatCount == 0) Ui.buzz(this, 6)
            return true
        }
        if (Prefs.volumeKeys && keyCode == KeyEvent.KEYCODE_VOLUME_MUTE) { RemoteHub.send { it.mute(!(state?.muted ?: false)) }; return true }
        return super.onKeyDown(keyCode, event)
    }

    override fun onKeyUp(keyCode: Int, event: KeyEvent): Boolean =
        if (Prefs.volumeKeys && (keyCode == KeyEvent.KEYCODE_VOLUME_UP || keyCode == KeyEvent.KEYCODE_VOLUME_DOWN)) true else super.onKeyUp(keyCode, event)

    // ---------------------------------------------------------------- remote events
    override fun onStart() {
        super.onStart()
        Prefs.lastDevice?.let { RemoteHub.use(it) }
        RemoteHub.retain()
        RemoteHub.add(this)
        Pointer.apply(air.air)                 // the settings page may have changed them
        if (current == "air") air.listen(true)
    }

    override fun onStop() {
        RemoteHub.send { it.releaseAll() }
        air.cancel()
        air.listen(false)
        RemoteHub.remove(this)
        RemoteHub.release()
        super.onStop()
    }

    override fun onDestroy() {
        // Closing the remote closes its mini remote too.
        if (isFinishing) stopService(Intent(this, BubbleService::class.java))
        super.onDestroy()
    }

    override fun onRemoteStatus(status: RemoteHub.Status) {
        // Connected: only the green point (the name says which projector); otherwise the state in words.
        val word = getString(when (status) {
            RemoteHub.Status.PAIRED -> R.string.st_paired
            RemoteHub.Status.CONNECTING -> R.string.st_connecting
            RemoteHub.Status.OFFLINE -> R.string.st_offline
            RemoteHub.Status.UNPAIRED -> R.string.st_unpaired
            RemoteHub.Status.NONE -> R.string.st_none
        })
        val ok = status == RemoteHub.Status.PAIRED
        this.status.text = if (ok) "" else word
        this.status.contentDescription = word
        this.status.setCompoundDrawablesRelative(null, null, if (ok) Ui.Dot(this, Ui.MEDIA) else null, null)
        this.status.setTextColor(if (status == RemoteHub.Status.OFFLINE) Ui.LUX else Ui.MUTE)
        if (status == RemoteHub.Status.UNPAIRED) { toast(getString(R.string.unpaired_msg)); finish() }
    }

    override fun onRemoteState(state: RemoteState) {
        this.state = state
        level.max = state.volMax; level.level = state.vol; level.muted = state.muted
        levelText.text = if (state.muted) getString(R.string.muted) else "${state.vol} / ${state.volMax}"
        val fr = when {
            state.screen == "photo" -> getString(R.string.front_photo)
            state.screen.startsWith("app:") || state.screen.startsWith("video:") -> state.screen.substringAfter(':')
            state.frontState == "app" -> state.frontName.ifEmpty { getString(R.string.front_app) }
            state.frontState == "console" -> getString(R.string.front_console)
            else -> ""
        }
        frontRow.visibility = if (fr.isEmpty()) View.GONE else View.VISIBLE
        front.text = getString(R.string.front_open, fr)
        val n = state.np
        np.visibility = if (n == null) View.GONE else View.VISIBLE
        if (n != null) npText.text = "${n.file}\n≈ ${fmt(n.posMs)}" + (if (n.durS > 0) " / ${fmt(n.durS * 1000)}" else "") + if (n.paused) "  ❚❚" else ""
    }

    private fun fmt(ms: Int): String { val s = ms / 1000; return "%d:%02d".format(s / 60, s % 60) }

    override fun onApps(apps: List<RemoteApp>) = renderApps(apps)

    override fun onRemoteMessage(type: String, m: Map<String, Any?>) {
        when (type) {
            "rtt" -> {}
            "error" -> toast((m["text"] as? String)?.takeIf { it.isNotBlank() } ?: getString(R.string.err_remote))
            "info" -> toast((m["text"] as? String) ?: "")
            "untyped" -> showUntyped()
            "laser" -> laserWhere = when (m["where"]) {
                "menu" -> getString(R.string.laser_menu); "photo" -> getString(R.string.laser_photo); else -> getString(R.string.laser_none)
            }
        }
    }

    private fun toast(s: String) = Toast.makeText(this, s, Toast.LENGTH_SHORT).show()
    private fun toastUi(s: String) = runOnUiThread { toast(s) }

    @Suppress("unused") private val keepLocale = Locale.ROOT

    companion object {
        const val REQ_PHOTO = 21
        const val REQ_VIDEO = 22
    }
}
