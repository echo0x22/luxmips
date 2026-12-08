// SPDX-License-Identifier: GPL-2.0-only
// The air mouse: phone orientation to laser-dot position or relative mouse motion, with the vector
// and quaternion helpers, the 1€ filter and gyroscope bias tracking it needs.
package org.luxmips.link.air

import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.asin
import kotlin.math.atan
import kotlin.math.atan2
import kotlin.math.cos
import kotlin.math.exp
import kotlin.math.hypot
import kotlin.math.max
import kotlin.math.roundToInt
import kotlin.math.sin
import kotlin.math.sqrt
import kotlin.math.tan

/** 3-vectors as DoubleArray(3); quaternions as DoubleArray(4) = (w, x, y, z), unit, device -> world. */
object V {
    fun dot(a: DoubleArray, b: DoubleArray) = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
    fun cross(a: DoubleArray, b: DoubleArray) = doubleArrayOf(a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
    fun norm(a: DoubleArray): DoubleArray { val l = sqrt(dot(a, a)).takeIf { it > 0 } ?: 1.0; return doubleArrayOf(a[0] / l, a[1] / l, a[2] / l) }
    fun len(a: DoubleArray) = sqrt(dot(a, a))
}

object Q {
    fun norm(q: DoubleArray): DoubleArray {
        val l = sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]).takeIf { it > 0 } ?: 1.0
        return doubleArrayOf(q[0] / l, q[1] / l, q[2] / l, q[3] / l)
    }
    fun mul(a: DoubleArray, b: DoubleArray) = doubleArrayOf(
        a[0] * b[0] - a[1] * b[1] - a[2] * b[2] - a[3] * b[3],
        a[0] * b[1] + a[1] * b[0] + a[2] * b[3] - a[3] * b[2],
        a[0] * b[2] - a[1] * b[3] + a[2] * b[0] + a[3] * b[1],
        a[0] * b[3] + a[1] * b[2] - a[2] * b[1] + a[3] * b[0],
    )
    fun conj(q: DoubleArray) = doubleArrayOf(q[0], -q[1], -q[2], -q[3])
    /** Rotate [v] by [q] (device -> world). */
    fun rot(q: DoubleArray, v: DoubleArray): DoubleArray {
        val t = doubleArrayOf(2 * (q[2] * v[2] - q[3] * v[1]), 2 * (q[3] * v[0] - q[1] * v[2]), 2 * (q[1] * v[1] - q[2] * v[0]))
        return doubleArrayOf(
            v[0] + q[0] * t[0] + q[2] * t[2] - q[3] * t[1],
            v[1] + q[0] * t[1] + q[3] * t[0] - q[1] * t[2],
            v[2] + q[0] * t[2] + q[1] * t[1] - q[2] * t[0],
        )
    }
    fun rotInv(q: DoubleArray, v: DoubleArray) = rot(conj(q), v)
    fun axisAngle(axis: DoubleArray, rad: Double): DoubleArray {
        val a = V.norm(axis)
        val s = sin(rad / 2)
        return doubleArrayOf(cos(rad / 2), a[0] * s, a[1] * s, a[2] * s)
    }
    /** Integrate body rates [w] (rad/s about device x, y, z) over [dt]. */
    fun integrate(q: DoubleArray, w: DoubleArray, dt: Double): DoubleArray {
        val n = V.len(w)
        if (n < 1e-9) return q
        val h = 0.5 * n * dt
        val s = sin(h) / n
        return norm(mul(q, doubleArrayOf(cos(h), w[0] * s, w[1] * s, w[2] * s)))
    }
}

/** The 1€ filter (Casiez et al. 2012): little lag when moving fast, little jitter when still. */
class OneEuro(private val minCut: Double, private val beta: Double, private val dCut: Double) {
    private var x = Double.NaN
    private var dx = 0.0
    private fun alpha(cut: Double, dt: Double) = 1.0 / (1.0 + 1.0 / (2 * PI * cut * dt))
    fun filter(v: Double, dt: Double): Double {
        if (x.isNaN()) { x = v; dx = 0.0; return v }
        val d = (v - x) / dt
        dx += alpha(dCut, dt) * (d - dx)
        x += alpha(minCut + beta * abs(dx), dt) * (v - x)
        return x
    }
    fun reset() { x = Double.NaN; dx = 0.0 }
}

/**
 * The air mouse of luxremote's page, native: the attitude comes from Android's
 * game rotation vector (gyro + accelerometer fusion, no magnetometer, so no compass jumps indoors),
 * the rates from the gyroscope, both at the sensor's full rate.
 *
 * Both modes fix a frame at the press: aim0 = the phone's natural pointing ray in the device frame
 * (screen top in a remote grip, the back in an upright camera grip; made horizontal), and the
 * world's forward and right at that moment. A twist about the line of sight moves nothing.
 *
 * - LASER: an absolute red dot the projector draws (never the mouse). The picture spans
 *   576°/speed across (36° at 16: a 2 m picture seen from 3 m), 16:9 high. Past an edge the frame
 *   follows the phone. A 1€ filter in picture pixels. "laser X Y" in 0..10000.
 * - POINTER: the menu's pointer ("m DX DY") from the world yaw and pitch rates in the press frame,
 *   a soft dead zone (0.4°/s subtracted) and a gain rising with speed (0.6...1.5 × speed per degree).
 *   A quick tap clicks.
 */
class AirMouse(private val out: Output) {
    enum class Mode { LASER, POINTER }

    interface Output {
        fun laser(x: Int, y: Int)
        fun laserOff()
        fun move(dx: Int, dy: Int)
    }

    companion object {
        const val D2R = PI / 180
        const val R2D = 180 / PI
        private val UP = doubleArrayOf(0.0, 0.0, 1.0)

        fun screenTop(angle: Int): DoubleArray = when ((angle % 360 + 360) % 360) {
            90 -> doubleArrayOf(1.0, 0.0, 0.0)
            270 -> doubleArrayOf(-1.0, 0.0, 0.0)
            180 -> doubleArrayOf(0.0, -1.0, 0.0)
            else -> doubleArrayOf(0.0, 1.0, 0.0)
        }

        /** The device's natural pointing ray made horizontal to gravity [u] (u in device coordinates). */
        fun naturalAimDev(u: DoubleArray, angle: Int): DoubleArray {
            val top = screenTop(angle)
            val f = ((abs(u[2]) - 0.15) / 0.55).coerceIn(0.0, 1.0)  // flat or tilted: screen top; upright: the back
            var p = doubleArrayOf(f * top[0], f * top[1], f * top[2] - (1 - f))
            val pu = V.dot(p, u)
            p = doubleArrayOf(p[0] - pu * u[0], p[1] - pu * u[1], p[2] - pu * u[2])
            if (V.len(p) < 0.08) {
                val alt = if (abs(u[1]) < 0.8) doubleArrayOf(0.0, 1.0, 0.0) else doubleArrayOf(0.0, 0.0, -1.0)
                val au = V.dot(alt, u)
                p = doubleArrayOf(alt[0] - au * u[0], alt[1] - au * u[1], alt[2] - au * u[2])
            }
            return V.norm(p)
        }

        private fun wrap(a: Double) = if (a > PI) a - 2 * PI else if (a < -PI) a + 2 * PI else a
        private fun smoothstep(a: Double, b: Double, v: Double): Double { val x = ((v - a) / (b - a)).coerceIn(0.0, 1.0); return x * x * (3 - 2 * x) }
    }

    /** LUXLINK: the dot follows the phone's angle 1:1 (default). KDE: relative, as KDE Connect's Presenter. */
    enum class LaserStyle { LUXLINK, KDE }
    /** LUXLINK: rate-proportional with a soft dead zone and speed gain (default). KDE: KDE Connect's MousePad gyro curve. */
    enum class MouseCurve { LUXLINK, KDE }
    /** FOLLOW: past an edge the frame follows, so the dot leaves the edge as soon as you turn back. STICK: come back the whole way. */
    enum class Edges { FOLLOW, STICK }
    /** AUTO: gravity-referenced rates, any grip. PORTRAIT / LANDSCAPE: the phone's own axes, as KDE reads them. */
    enum class Hand { AUTO, PORTRAIT, LANDSCAPE }

    var laserStyle = LaserStyle.LUXLINK
    var mouseCurve = MouseCurve.LUXLINK
    var edges = Edges.FOLLOW
    var hand = Hand.AUTO
    /** Each press starts the dot in the middle (otherwise it continues where it was). */
    var recenterOnPress = true
    /** The pointer's dead zone in °/s (LuxLink curve); the KDE curve scales its 0.25 px by deadZone / 0.4. */
    var deadZone = 0.4

    var mode = Mode.LASER
        set(v) { if (v != field) { stop(); field = v; if (v == Mode.POINTER) showPointer() } }
    /** 4..40, default 16 (the page's "speed"). */
    var speed = 16.0
    /** Minimum time between two messages (the menu draws at 60 Hz; the sensor may run at 200+). */
    var minIntervalUs = 8_000L

    var active = false; private set
    /** Where the dot (laser) or the projector's arrow (pointer) is, 0..10000 of the picture; -1: not yet. */
    var lastX = -1; private set
    var lastY = -1; private set
    /**
     * Pointer mode: the projector's arrow, mirrored from the moves we send so the phone can show it
     * (1/16 px; the menu adds 1.5 px per unit and keeps it inside the 1280x720 picture, ui/pointer.c).
     * Moves from elsewhere (the touchpad, a USB mouse) are not seen: Center puts both in the middle.
     */
    private var ptrX = 640 * 16
    private var ptrY = 360 * 16

    private fun showPointer() { lastX = ptrX * 10000 / (1280 * 16); lastY = ptrY * 10000 / (720 * 16) }

    /** Pointer mode's Center: the projector puts its arrow in the middle ("center"), and so do we. */
    fun centerPointer() { ptrX = 640 * 16; ptrY = 360 * 16; if (mode == Mode.POINTER) showPointer() }
    /** Angles of the dot (laser) or the rates (pointer), for the screen. */
    var readout = ""; private set

    private var aim0: DoubleArray? = null
    private var fwd0 = doubleArrayOf(1.0, 0.0, 0.0)
    private var right0 = doubleArrayOf(0.0, -1.0, 0.0)
    private var rightP = right0
    private var frameAngle = 0
    private var yawOff = 0.0
    private var elOff = 0.0
    private var sentX = -1
    private var sentY = -1
    private var sentAtUs = 0L
    private var fx = 0.0
    private var fy = 0.0
    private var pendingDx = 0
    private var pendingDy = 0
    private var moved = 0
    private var pressUs = 0L
    /**
     * Stabilisation against the hand's tremor and the sensor's jitter, without lag you can feel:
     * - LASER: a 1€ filter in picture pixels. Its cut-off rises with speed (beta), so a flick passes
     *   at once and only slow, small motion is calmed; STRONG lowers the slow cut-off further.
     * - POINTER: the same filter on the yaw and pitch rates, and an adaptive dead zone: while the
     *   hand is still (rates under 3°/s for 150 ms) the dead zone widens (LIGHT 0.9°/s, STRONG
     *   1.6°/s), and it is back to 0.4°/s as soon as the hand moves.
     * OFF: the raw path (the 0.4°/s dead zone of the pointer stays).
     */
    enum class Stabilization(val minCut: Double, val beta: Double, val stillZone: Double) {
        OFF(0.0, 0.0, 0.4), LIGHT(1.5, 0.01, 0.9), STRONG(0.6, 0.005, 1.6)
    }

    var stabilization = Stabilization.LIGHT
        set(v) { field = v; makeFilters() }

    private var fX = OneEuro(1.5, 0.01, 8.0)
    private var fY = OneEuro(1.5, 0.01, 8.0)
    // the pointer's rate filters work in °/s: their beta is in s/°
    private var fYaw = OneEuro(2.0, 0.08, 8.0)
    private var fPitch = OneEuro(2.0, 0.08, 8.0)
    private var stillFor = 0.0

    private fun makeFilters() {
        val st = stabilization
        if (st == Stabilization.OFF) return
        fX = OneEuro(st.minCut, st.beta, 8.0); fY = OneEuro(st.minCut, st.beta, 8.0)
        val rc = if (st == Stabilization.STRONG) 1.2 else 2.5
        fYaw = OneEuro(rc, 0.08, 8.0); fPitch = OneEuro(rc, 0.08, 8.0)
    }

    /** Kept for old settings (0..100): maps onto [stabilization]. */
    var smoothing = 50
        set(v) {
            field = v.coerceIn(0, 100)
            stabilization = when { field == 0 -> Stabilization.OFF; field <= 60 -> Stabilization.LIGHT; else -> Stabilization.STRONG }
        }

    private fun halfWidth() = (576.0 / speed).coerceIn(14.0, 110.0) * D2R / 2

    private fun zero(q: DoubleArray, angle: Int, keepPosition: Boolean) {
        frameAngle = angle
        val a = naturalAimDev(Q.rotInv(q, UP), angle)
        aim0 = a
        val fw = Q.rot(q, a)
        fwd0 = V.norm(doubleArrayOf(fw[0], fw[1], 0.0))
        right0 = doubleArrayOf(fwd0[1], -fwd0[0], 0.0)                 // fwd0 × up
        rightP = right0
        val keep = keepPosition && mode == Mode.LASER && sentX >= 0
        val tw = tan(halfWidth())
        yawOff = if (keep) -atan((sentX / 5000.0 - 1) * tw) else 0.0
        elOff = if (keep) -atan((1 - sentY / 5000.0) * tw * 9 / 16) else 0.0
        sentX = -1; sentY = -1; fx = 0.0; fy = 0.0; stillFor = 0.0
        fX.reset(); fY.reset(); fYaw.reset(); fPitch.reset()
    }

    /** Press (or latch on). [q]: attitude now; [angle]: screen rotation in degrees. */
    fun start(q: DoubleArray, angle: Int, tUs: Long) {
        active = true
        moved = 0
        pressUs = tUs
        pendingDx = 0; pendingDy = 0
        val keep = !recenterOnPress && lastX >= 0
        val kx = kdeX; val ky = kdeY
        zero(q, effAngle(angle), keep)
        if (keep) { sentX = lastX; sentY = lastY; zero(q, effAngle(angle), true) }
        if (laserStyle == LaserStyle.KDE) { if (keep) { kdeX = kx; kdeY = ky } else { kdeX = 0.5; kdeY = 0.5; kdeVX = 0.5; kdeVY = 0.5 } }
        if (mode == Mode.LASER) { if (laserStyle == LaserStyle.KDE) kdeSend(tUs, true) else laser(q, 1.0 / 60, tUs, force = true) }
    }

    private fun effAngle(angle: Int) = when (hand) { Hand.PORTRAIT -> 0; Hand.LANDSCAPE -> 90; Hand.AUTO -> angle }

    // ---------------------------------------------------------------- the KDE-style modes
    private var kdeX = 0.5; private var kdeY = 0.5          // shown position, 0..1
    private var kdeVX = 0.5; private var kdeVY = 0.5        // virtual position (Edges.STICK)

    /**
     * Yaw and pitch rates in rad/s, positive = turn left / tilt up. AUTO: about world up and the
     * press-time right (any grip). PORTRAIT: the phone's z and x (KDE). LANDSCAPE: z and -y.
     */
    private fun rates(q: DoubleArray, wDeg: DoubleArray): Pair<Double, Double> = when (hand) {
        Hand.AUTO -> {
            val ww = Q.rot(q, wDeg)
            val r = Q.rot(q, aim0 ?: doubleArrayOf(0.0, 1.0, 0.0))
            val h = hypot(r[0], r[1])
            if (h >= 0.2) rightP = doubleArrayOf(r[1] / h, -r[0] / h, 0.0)
            ww[2] * D2R to V.dot(ww, rightP) * D2R
        }
        Hand.PORTRAIT -> wDeg[2] * D2R to wDeg[0] * D2R
        Hand.LANDSCAPE -> wDeg[2] * D2R to -wDeg[1] * D2R
    }

    /**
     * KDE Connect's Presenter, at any sensor rate: per 20 ms of motion dx = -wz*s, dy = -wx*s*W/H in
     * fractions of the picture (s = 0.036 at the default speed, KDE's middle setting); the dot
     * starts in the middle and is clamped to the picture (FOLLOW) or kept virtual (STICK).
     */
    private fun kdeLaser(q: DoubleArray, wDeg: DoubleArray, dt: Double, tUs: Long) {
        var (wz, wx) = rates(q, wDeg)
        if (stabilization != Stabilization.OFF) { wz = fYaw.filter(wz * R2D, dt) * D2R; wx = fPitch.filter(wx * R2D, dt) * D2R }
        val s = 0.036 * speed / 16.0 * (dt / 0.02)
        kdeVX += -wz * s; kdeVY += -wx * s * 16.0 / 9.0
        if (edges == Edges.FOLLOW) { kdeVX = kdeVX.coerceIn(0.0, 1.0); kdeVY = kdeVY.coerceIn(0.0, 1.0) }
        kdeX = kdeVX.coerceIn(0.0, 1.0); kdeY = kdeVY.coerceIn(0.0, 1.0)
        readout = "%.0f°/s · %.0f°/s".format(wz * R2D, wx * R2D)
        kdeSend(tUs, false)
    }

    private fun kdeSend(tUs: Long, force: Boolean) {
        val x = (kdeX * 10000).roundToInt(); val y = (kdeY * 10000).roundToInt()
        lastX = x; lastY = y
        val due = tUs - sentAtUs
        if (force || ((sentX < 0 || abs(x - sentX) >= 2 || abs(y - sentY) >= 2) && due >= minIntervalUs) || due >= 150_000) {
            out.laser(x, y); sentX = x; sentY = y; sentAtUs = tUs
        }
    }

    /** KDE Connect's MousePad gyro curve per 20 ms: -w*70*g, a 0.25 px dead zone, then *g again (g^2). */
    private fun kdePointer(q: DoubleArray, wDeg: DoubleArray, dt: Double, tUs: Long) {
        var (wz, wx) = rates(q, wDeg)
        if (stabilization != Stabilization.OFF) { wz = fYaw.filter(wz * R2D, dt) * D2R; wx = fPitch.filter(wx * R2D, dt) * D2R }
        val g = speed / 16.0
        val per = dt / 0.02
        val zone = 0.25 * deadZone / 0.4
        var x = -wz * 70 * g; var y = -wx * 70 * g
        x = if (abs(x) < zone) 0.0 else x * g
        y = if (abs(y) < zone) 0.0 else y * g
        fx += x * per; fy += y * per
        val dx = fx.toInt(); val dy = fy.toInt()
        if (dx != 0 || dy != 0) { pendingDx += dx; pendingDy += dy; fx -= dx; fy -= dy }
        readout = "%.0f°/s · %.0f°/s".format(wz * R2D, wx * R2D)
        if (tUs - sentAtUs >= minIntervalUs) { sentAtUs = tUs; flushMove(false) }
    }

    /** Release; true when it was a quick tap (Pointer mode clicks then). */
    fun stop(tUs: Long = pressUs): Boolean {
        if (!active) return false
        active = false
        flushMove(true)
        if (mode == Mode.LASER) out.laserOff()
        return tUs - pressUs < 230_000 && moved < 10
    }

    /** Recentre: the dot back in the middle (laser) or a fresh frame (pointer). */
    fun recenter(q: DoubleArray, angle: Int) {
        if (active) {
            zero(q, effAngle(angle), false)
            kdeX = 0.5; kdeY = 0.5; kdeVX = 0.5; kdeVY = 0.5
            if (mode == Mode.LASER) { if (laserStyle == LaserStyle.KDE) kdeSend(0, true) else laser(q, 1.0 / 60, 0, force = true) }
        }
    }

    /** One sensor sample. [rateDeg]: body rates about device x, y, z in °/s (null: none this time). */
    fun update(q: DoubleArray, rateDeg: DoubleArray?, dt: Double, tUs: Long, angle: Int) {
        if (!active) return
        val ang = effAngle(angle)
        if (aim0 == null || frameAngle != ang) zero(q, ang, true)
        when {
            mode == Mode.LASER && laserStyle == LaserStyle.KDE -> if (rateDeg != null) kdeLaser(q, rateDeg, dt, tUs)
            mode == Mode.LASER -> laser(q, dt, tUs)
            rateDeg == null -> {}
            mouseCurve == MouseCurve.KDE -> kdePointer(q, rateDeg, dt, tUs)
            else -> pointer(q, rateDeg, dt, tUs)
        }
    }

    private fun laser(q: DoubleArray, dt: Double, tUs: Long, force: Boolean = false) {
        val a0 = aim0 ?: return
        val r = Q.rot(q, a0)
        val hw = halfWidth()
        val tw = tan(hw)
        val th = tw * 9 / 16
        val hh = atan(th)
        var a = wrap(atan2(V.dot(r, right0), V.dot(r, fwd0)) - yawOff)
        var e = asin(r[2].coerceIn(-1.0, 1.0)) - elOff
        if (edges == Edges.FOLLOW) {
            if (a > hw) { yawOff = wrap(yawOff + a - hw); a = hw } else if (a < -hw) { yawOff = wrap(yawOff + a + hw); a = -hw }
            if (e > hh) { elOff += e - hh; e = hh } else if (e < -hh) { elOff += e + hh; e = -hh }
        } else { a = a.coerceIn(-hw, hw); e = e.coerceIn(-hh, hh) }
        val rawX = 1280 * (0.5 + tan(a) / (2 * tw)); val rawY = 720 * (0.5 - tan(e) / (2 * th))
        val off = stabilization == Stabilization.OFF
        val px = if (off) rawX else fX.filter(rawX, dt)
        val py = if (off) rawY else fY.filter(rawY, dt)
        val x = (px / 0.128).roundToInt().coerceIn(0, 10000)
        val y = (py / 0.072).roundToInt().coerceIn(0, 10000)
        lastX = x; lastY = y
        readout = "%.1f° · %.1f°".format(a * R2D, e * R2D)
        val due = tUs - sentAtUs
        val changed = sentX < 0 || abs(x - sentX) >= 2 || abs(y - sentY) >= 2
        if (force || (changed && due >= minIntervalUs) || due >= 150_000) {
            out.laser(x, y)
            sentX = x; sentY = y; sentAtUs = tUs
        }
    }

    private fun pointer(q: DoubleArray, w: DoubleArray, dt: Double, tUs: Long) {
        val a0 = aim0 ?: return
        val ww = Q.rot(q, w)
        val r = Q.rot(q, a0)
        val h = hypot(r[0], r[1])
        if (h >= 0.2) rightP = doubleArrayOf(r[1] / h, -r[0] / h, 0.0)  // horizontal(r) × up
        var yr = ww[2]
        var pr = V.dot(ww, rightP)                                       // °/s: left +, up +
        if (stabilization != Stabilization.OFF) { yr = fYaw.filter(yr, dt); pr = fPitch.filter(pr, dt) }
        val v = hypot(yr, pr)
        // adaptive dead zone: wider while the hand rests, the normal one as soon as it moves
        stillFor = if (v < 3.0) stillFor + dt else 0.0
        val zone = if (stillFor > 0.15) maxOf(deadZone, stabilization.stillZone * deadZone / 0.4) else deadZone
        if (v > 1e-6) {
            val k = max(0.0, v - zone) * speed * (0.6 + 0.9 * smoothstep(3.0, 40.0, v)) * dt / v
            fx -= yr * k
            fy -= pr * k
            val dx = fx.toInt()
            val dy = fy.toInt()
            if (dx != 0 || dy != 0) {
                pendingDx += dx; pendingDy += dy
                fx -= dx; fy -= dy
            }
        }
        readout = "%.0f°/s · %.0f°/s".format(-yr, -pr)
        if (tUs - sentAtUs >= minIntervalUs) { sentAtUs = tUs; flushMove(false) }
    }

    private fun flushMove(@Suppress("UNUSED_PARAMETER") final: Boolean) {
        if (pendingDx == 0 && pendingDy == 0) return
        out.move(pendingDx, pendingDy)
        if (mode == Mode.POINTER) {
            ptrX = (ptrX + pendingDx * 24).coerceIn(0, 1280 * 16 - 16)
            ptrY = (ptrY + pendingDy * 24).coerceIn(0, 720 * 16 - 16)
            showPointer()
        }
        moved += abs(pendingDx) + abs(pendingDy)
        pendingDx = 0; pendingDy = 0
    }
}

/**
 * Gyro bias for phones whose gyroscope arrives uncalibrated (the platform's calibrated sensor
 * normally does this): learnt only while the phone lies still, never during a press.
 */
class GyroBias {
    val bias = DoubleArray(3)
    private var rest = 0.0
    private var aLp = 0.0
    private var aRef = 0.0
    fun update(rawDeg: DoubleArray, accelMag: Double, dt: Double, busy: Boolean): DoubleArray {
        if (aLp == 0.0) { aLp = accelMag; aRef = accelMag }
        aLp += (accelMag - aLp) * (1 - exp(-dt / 0.15))
        val w = DoubleArray(3) { rawDeg[it] - bias[it] }
        if (!busy && accelMag > 2 && V.len(w) < 0.5 && abs(aLp - aRef) < 0.05) {
            rest += dt
            if (rest > 1.5) {
                val k = 1 - exp(-dt / 4)
                for (i in 0..2) bias[i] = (bias[i] + k * (rawDeg[i] - bias[i])).coerceIn(-1.0, 1.0)
                return DoubleArray(3) { rawDeg[it] - bias[it] }
            }
        } else { rest = 0.0; aRef = aLp }
        return w
    }
}

