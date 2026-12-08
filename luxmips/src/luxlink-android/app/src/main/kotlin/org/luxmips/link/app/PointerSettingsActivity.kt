// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.os.Bundle
import android.view.ViewGroup
import android.widget.LinearLayout
import org.luxmips.link.R
import org.luxmips.link.air.AirMouse
import org.luxmips.link.app.Ui.Option
import org.luxmips.link.app.Ui.T
import org.luxmips.link.app.Ui.dp

/** How the laser and the air mouse follow the phone. */
class PointerSettingsActivity : BaseActivity() {
    private lateinit var body: LinearLayout

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        body = Ui.col(this).apply { setPadding(dp(24), dp(18), dp(24), dp(28)) }
        build()
        val top = Ui.constrained(this, Ui.scroller(this, body))
        setContentView(top)
        Ui.edgeToEdge(this, top)
    }

    private fun build() {
        val c = body
        c.removeAllViews()
        c.addView(Ui.title(this, getString(R.string.ptr_title), Ui.CAST), Ui.lp(bottom = dp(10)))
        c.addView(Ui.text(this, getString(R.string.ptr_intro), T.SMALL, Ui.DIM))
        c.addView(Ui.group(this, getString(R.string.ptr_group_style)))
        c.addView(Ui.picker(this, getString(R.string.ptr_laser), listOf(
            Option(getString(R.string.ptr_laser_follow), "luxlink", getString(R.string.ptr_laser_follow_sub)),
            Option(getString(R.string.ptr_laser_center), "kde", getString(R.string.ptr_laser_center_sub))), Pointer.laserStyle) { Pointer.laserStyle = it })
        c.addView(Ui.picker(this, getString(R.string.ptr_mouse), listOf(
            Option(getString(R.string.ptr_mouse_smooth), "luxlink", getString(R.string.ptr_mouse_smooth_sub)),
            Option(getString(R.string.ptr_mouse_accel), "kde", getString(R.string.ptr_mouse_accel_sub))), Pointer.mouseCurve) { Pointer.mouseCurve = it })
        c.addView(Ui.picker(this, getString(R.string.ptr_hand), listOf(
            Option(getString(R.string.ptr_hand_auto), "auto", getString(R.string.ptr_hand_auto_sub)),
            Option(getString(R.string.ptr_hand_portrait), "portrait", getString(R.string.ptr_hand_portrait_sub)),
            Option(getString(R.string.ptr_hand_landscape), "landscape", getString(R.string.ptr_hand_landscape_sub))), Pointer.hand) { Pointer.hand = it })
        c.addView(Ui.picker(this, getString(R.string.ptr_edges), listOf(
            Option(getString(R.string.ptr_edges_follow), "follow", getString(R.string.ptr_edges_follow_sub)),
            Option(getString(R.string.ptr_edges_stick), "stick", getString(R.string.ptr_edges_stick_sub))), Pointer.edges) { Pointer.edges = it })
        c.addView(toggleRow(this, getString(R.string.ptr_recenter), getString(R.string.ptr_recenter_sub), Pointer.recenter) { Pointer.recenter = it })

        c.addView(Ui.group(this, getString(R.string.ptr_group_feel)))
        slider(c, R.string.air_speed, 4, 40, Pointer.speed, { "$it" }) { Pointer.speed = it }
        c.addView(Ui.picker(this, getString(R.string.air_smooth), listOf(
            Option(getString(R.string.stab_off), "off", getString(R.string.stab_off_sub)),
            Option(getString(R.string.stab_light), "light", getString(R.string.stab_light_sub)),
            Option(getString(R.string.stab_strong), "strong", getString(R.string.stab_strong_sub))), Prefs.airStab) { Prefs.airStab = it })
        slider(c, R.string.ptr_deadzone, 0, 30, Pointer.deadZoneTenths, { getString(R.string.dps, "%.1f".format(it / 10.0)) }) { Pointer.deadZoneTenths = it }
        c.addView(Ui.action(this, getString(R.string.ptr_reset), null, chevron = false) { Pointer.reset(); build(); toast(getString(R.string.ptr_reset_done)) }, Ui.lp(top = dp(24)))
    }

    private fun toast(s: String) = android.widget.Toast.makeText(this, s, android.widget.Toast.LENGTH_SHORT).show()

    private fun slider(c: LinearLayout, label: Int, min: Int, max: Int, value: Int, fmt: (Int) -> String, set: (Int) -> Unit) {
        val r = Ui.row(this)
        r.addView(Ui.text(this, getString(label), T.ROW, Ui.INK), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        val v = Ui.text(this, fmt(value), T.LIST, Ui.LUX)
        r.addView(v)
        c.addView(r, Ui.lp(top = dp(18)))
        c.addView(LevelView(this, min, max) { x -> v.text = fmt(x); set(x) }.apply { level = value }, Ui.lp(bottom = dp(6)))
    }
}

/** The pointing settings, read by the air mouse (AirController.apply). */
object Pointer {
    var laserStyle: String get() = p("laser_style", "luxlink"); set(v) = put("laser_style", v)
    var mouseCurve: String get() = p("mouse_curve", "luxlink"); set(v) = put("mouse_curve", v)
    var speed: Int get() = Prefs.airSpeed; set(v) { Prefs.airSpeed = v }
    var deadZoneTenths: Int get() = pi("dead_zone", 4); set(v) = puti("dead_zone", v)
    var recenter: Boolean get() = pi("recenter", 1) == 1; set(v) = puti("recenter", if (v) 1 else 0)
    var edges: String get() = p("edges", "follow"); set(v) = put("edges", v)
    var hand: String get() = p("hand", "auto"); set(v) = put("hand", v)

    fun reset() {
        laserStyle = "luxlink"; mouseCurve = "luxlink"; speed = 16; Prefs.airStab = "light"
        deadZoneTenths = 4; recenter = true; edges = "follow"; hand = "auto"
    }

    fun apply(a: AirMouse) {
        a.laserStyle = if (laserStyle == "kde") AirMouse.LaserStyle.KDE else AirMouse.LaserStyle.LUXLINK
        a.mouseCurve = if (mouseCurve == "kde") AirMouse.MouseCurve.KDE else AirMouse.MouseCurve.LUXLINK
        a.speed = speed.toDouble()
        a.stabilization = when (Prefs.airStab) { "off" -> AirMouse.Stabilization.OFF; "strong" -> AirMouse.Stabilization.STRONG; else -> AirMouse.Stabilization.LIGHT }
        a.deadZone = deadZoneTenths / 10.0
        a.recenterOnPress = recenter
        a.edges = if (edges == "stick") AirMouse.Edges.STICK else AirMouse.Edges.FOLLOW
        a.hand = when (hand) { "portrait" -> AirMouse.Hand.PORTRAIT; "landscape" -> AirMouse.Hand.LANDSCAPE; else -> AirMouse.Hand.AUTO }
    }

    private val sp get() = LinkApp.app.getSharedPreferences("luxlink", android.content.Context.MODE_PRIVATE)
    private fun p(k: String, d: String) = sp.getString("ptr_$k", d)!!
    private fun put(k: String, v: String) = sp.edit().putString("ptr_$k", v).apply()
    private fun pi(k: String, d: Int) = sp.getInt("ptr_$k", d)
    private fun puti(k: String, v: Int) = sp.edit().putInt("ptr_$k", v).apply()
}
