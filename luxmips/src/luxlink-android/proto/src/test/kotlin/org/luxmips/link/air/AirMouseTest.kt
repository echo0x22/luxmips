// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.air

import kotlin.math.PI
import kotlin.math.abs
import kotlin.math.tan
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue

/** The air mouse's geometry, as the web page's gyro tests check it (luxremote test/gyrotest.py). */
class AirMouseTest {
    private class Rec : AirMouse.Output {
        var x = -1; var y = -1; var off = 0; var dx = 0; var dy = 0; var n = 0
        override fun laser(x: Int, y: Int) { this.x = x; this.y = y; n++ }
        override fun laserOff() { off++ }
        override fun move(dx: Int, dy: Int) { this.dx += dx; this.dy += dy }
    }

    private val d = PI / 180
    private fun rot(axis: DoubleArray, deg: Double) = Q.axisAngle(axis, deg * d)
    private val X = doubleArrayOf(1.0, 0.0, 0.0)
    private val Y = doubleArrayOf(0.0, 1.0, 0.0)
    private val Z = doubleArrayOf(0.0, 0.0, 1.0)
    /** Remote grip: the phone flat, screen up, top towards the wall, tilted up 25°. */
    private val grip = rot(X, 25.0)

    /** Hold the pose for 2 s at 200 Hz so the filter settles. */
    private fun hold(a: AirMouse, q: DoubleArray, w: DoubleArray = doubleArrayOf(0.0, 0.0, 0.0), angle: Int = 0, t0: Long = 0): Long {
        var t = t0
        repeat(400) { t += 5000; a.update(q, w, 0.005, t, angle) }
        return t
    }

    @Test fun laserFollowsTurnAndTiltOneToOne() {
        val r = Rec(); val a = AirMouse(r); a.speed = 16.0
        a.start(grip, 0, 0)
        assertEquals(5000, r.x); assertEquals(5000, r.y)
        // Turn left 5° about world up: the dot goes left by tan(5°)/tan(18°) of half the width.
        hold(a, Q.mul(rot(Z, 5.0), grip))
        val wantX = 5000 - tan(5 * d) / tan(18 * d) * 5000
        assertTrue(abs(r.x - wantX) < 15, "x ${r.x} vs $wantX")
        assertTrue(abs(r.y - 5000) < 15, "y stays: ${r.y}")
        // Tilt up 3° about the phone's own x (right) axis: the dot goes up.
        hold(a, Q.mul(rot(Z, 5.0), Q.mul(grip, rot(X, 3.0))), t0 = 2_000_000)
        val th = tan(18 * d) * 9 / 16
        val wantY = 5000 - tan(3 * d) / th * 5000
        assertTrue(abs(r.y - wantY) < 40, "y ${r.y} vs $wantY")
        a.stop(3_000_000)
        assertEquals(1, r.off)
    }

    @Test fun aTwistAboutTheLineOfSightMovesNothing() {
        val r = Rec(); val a = AirMouse(r)
        a.start(grip, 0, 0)
        // The ray is fixed in the device at the press (the screen top made horizontal): roll 40° about it.
        val aim = AirMouse.naturalAimDev(Q.rotInv(grip, Z), 0)
        hold(a, Q.mul(grip, rot(aim, 40.0)))
        assertTrue(abs(r.x - 5000) < 10 && abs(r.y - 5000) < 10, "${r.x},${r.y}")
    }

    @Test fun pastTheEdgeTheFrameFollows() {
        val r = Rec(); val a = AirMouse(r); a.speed = 16.0
        a.start(grip, 0, 0)
        var t = hold(a, Q.mul(rot(Z, -40.0), grip))      // far right: the dot stops on the edge
        assertEquals(10000, r.x)
        t = hold(a, Q.mul(rot(Z, -37.0), grip), t0 = t)    // 3° back: it leaves the edge at once
        assertTrue(r.x in 8000..9800, "x ${r.x}")
    }

    @Test fun landscapeUsesTheNewScreenTop() {
        val r = Rec(); val a = AirMouse(r)
        // Landscape (screen rotated 90°): the pointing ray is device +x.
        val q = rot(Y, -25.0)                              // tilt the right edge up
        a.start(q, 90, 0)
        hold(a, Q.mul(rot(Z, 5.0), q), angle = 90)
        assertTrue(r.x < 4000, "turned left in landscape: ${r.x}")
    }

    @Test fun pointerDeadZoneGainAndClick() {
        val r = Rec(); val a = AirMouse(r); a.mode = AirMouse.Mode.POINTER; a.speed = 16.0
        a.start(grip, 0, 0)
        // 0.3°/s of drift about world up (device z tilted): inside the dead zone, no move.
        val wz = Q.rotInv(grip, doubleArrayOf(0.0, 0.0, 0.3))
        hold(a, grip, wz)
        assertEquals(0, r.dx); assertEquals(0, r.dy)
        // 20°/s turning left for 2 s = 40°: the pointer moves left, ~speed × (0.6…1.5) per degree.
        val w = Q.rotInv(grip, doubleArrayOf(0.0, 0.0, 20.0))
        hold(a, grip, w, t0 = 2_000_000)
        assertTrue(r.dx < -40 * 16 * 0.6 && r.dx > -40 * 16 * 1.5, "dx ${r.dx}")
        assertTrue(abs(r.dy) < 20, "dy ${r.dy}")
        val quick = AirMouse(Rec()).apply { mode = AirMouse.Mode.POINTER }
        quick.start(grip, 0, 0)
        assertTrue(quick.stop(150_000), "a quick tap clicks")
    }

    @Test fun pointerPositionFollowsTheMovesLikeTheMenu() {
        val r = Rec(); val a = AirMouse(r)
        a.mode = AirMouse.Mode.POINTER
        assertEquals(5000, a.lastX); assertEquals(5000, a.lastY)          // the menu's Center: the middle
        a.start(grip, 0, 0)
        hold(a, grip, Q.rotInv(grip, doubleArrayOf(0.0, 0.0, 20.0)), t0 = 2_000_000)
        a.stop(5_000_000)
        // the menu: x += dx * 1.5 px, clamped to the picture
        val px = (640 * 16 + r.dx * 24).coerceIn(0, 1280 * 16 - 16)
        assertEquals(px * 10000 / (1280 * 16), a.lastX)
        assertTrue(a.lastX < 5000, "turned left: ${a.lastX}")
        a.centerPointer()
        assertEquals(5000, a.lastX); assertEquals(5000, a.lastY)
    }

    @Test fun messagesAreThrottled() {
        val r = Rec(); val a = AirMouse(r); a.minIntervalUs = 8000
        a.start(grip, 0, 0)
        // 400 samples at 200 Hz while turning: at most one message per 8 ms (+ the first).
        var t = 0L
        for (i in 0 until 400) { t += 5000; a.update(Q.mul(rot(Z, i * 0.05), grip), null, 0.005, t, 0) }
        assertTrue(r.n <= 2 * 1000 / 8 + 2, "${r.n} messages in 2 s")
        assertTrue(r.n >= 100)
    }

    // ---------------------------------------------------------------- stabilisation (jittery traces)
    private fun jitterX(st: AirMouse.Stabilization, seed: Int): Double {
        val r = Rec(); val a = AirMouse(r); a.stabilization = st; a.minIntervalUs = 0
        a.start(grip, 0, 0)
        val rnd = java.util.Random(seed.toLong())
        val xs = ArrayList<Int>()
        var t = 0L
        for (i in 0 until 1000) {                       // 5 s at 200 Hz: 8 Hz tremor of 0.12 deg + sensor noise 0.04 deg
            t += 5000
            val yaw = 0.12 * kotlin.math.sin(2 * PI * 8 * t / 1e6) + 0.04 * rnd.nextGaussian()
            val pitch = 0.10 * kotlin.math.sin(2 * PI * 6.3 * t / 1e6 + 1) + 0.04 * rnd.nextGaussian()
            a.update(Q.mul(rot(Z, yaw), Q.mul(grip, rot(X, pitch))), null, 0.005, t, 0)
            if (i > 200) xs.add(r.x)
        }
        val m = xs.average()
        return kotlin.math.sqrt(xs.sumOf { (it - m) * (it - m) } / xs.size)
    }

    @Test fun laserStabilisationCalmsTremor() {
        val off = jitterX(AirMouse.Stabilization.OFF, 1)
        val light = jitterX(AirMouse.Stabilization.LIGHT, 1)
        val strong = jitterX(AirMouse.Stabilization.STRONG, 1)
        assertTrue(light < off * 0.6, "light $light vs off $off")
        assertTrue(strong < light, "strong $strong vs light $light")
    }

    @Test fun laserStabilisationAddsNoFeltLag() {
        // a 15 deg flick to the left in 100 ms, then still: the light filter must arrive within 30 ms
        val r = Rec(); val a = AirMouse(r); a.stabilization = AirMouse.Stabilization.LIGHT; a.minIntervalUs = 0
        a.start(grip, 0, 0)
        var t = 0L
        val target = (5000 - tan(15 * d) / tan(18 * d) * 5000).toInt()
        var arrivedAt = -1L
        for (i in 0 until 200) {
            t += 5000
            val yaw = if (t <= 100_000) 15.0 * t / 100_000 else 15.0
            a.update(Q.mul(rot(Z, yaw), grip), null, 0.005, t, 0)
            if (arrivedAt < 0 && t > 100_000 && abs(r.x - target) < 100) arrivedAt = t
        }
        assertTrue(arrivedAt in 100_000..130_000, "arrived at ${arrivedAt / 1000} ms (motion ended at 100 ms)")
    }

    @Test fun pointerIgnoresAStillHandButNotSlowAiming() {
        fun moves(st: AirMouse.Stabilization, rateDeg: Double, noise: Double): Int {
            val r = Rec(); val a = AirMouse(r); a.mode = AirMouse.Mode.POINTER; a.stabilization = st; a.minIntervalUs = 0
            a.start(grip, 0, 0)
            val rnd = java.util.Random(7)
            var t = 0L
            for (i in 0 until 600) {
                t += 5000
                val w = Q.rotInv(grip, doubleArrayOf(noise * rnd.nextGaussian(), 0.0, rateDeg + noise * rnd.nextGaussian()))
                a.update(grip, w, 0.005, t, 0)
            }
            return abs(r.dx) + abs(r.dy)
        }
        // a resting hand: 0.6 deg/s of drift and 0.5 deg/s of jitter; off lets it creep, light keeps it still
        assertTrue(moves(AirMouse.Stabilization.OFF, 0.6, 0.5) > 0)
        assertEquals(0, moves(AirMouse.Stabilization.LIGHT, 0.6, 0.5))
        // a deliberate 20 deg/s turn keeps its gain within 10 %
        val off = moves(AirMouse.Stabilization.OFF, 20.0, 0.0); val light = moves(AirMouse.Stabilization.LIGHT, 20.0, 0.0)
        assertTrue(abs(light - off) < off * 0.1, "light $light off $off")
    }

    // ---------------------------------------------------------------- the optional KDE-style modes
    /** Turn at [rateDeg] about [axisWorld] for [secs] at 200 Hz, feeding the matching body rates. */
    private var clock = 1000L
    private fun drive(a: AirMouse, q0: DoubleArray, axisWorld: DoubleArray, rateDeg: Double, secs: Double, angle: Int = 0): DoubleArray {
        var q = q0; var t = clock
        val n = (secs * 200).toInt()
        for (i in 0 until n) {
            t += 5000
            q = Q.mul(rot(axisWorld, rateDeg * 0.005), q)
            val wBody = Q.rotInv(q, doubleArrayOf(axisWorld[0] * rateDeg, axisWorld[1] * rateDeg, axisWorld[2] * rateDeg))
            a.update(q, wBody, 0.005, t, angle)
        }
        clock = t
        return q
    }

    private fun kde(r: Rec, laser: Boolean = true) = AirMouse(r).apply {
        laserStyle = AirMouse.LaserStyle.KDE; mouseCurve = AirMouse.MouseCurve.KDE
        mode = if (laser) AirMouse.Mode.LASER else AirMouse.Mode.POINTER
        stabilization = AirMouse.Stabilization.OFF; minIntervalUs = 0
    }

    @Test fun kdeLaserStartsInTheMiddleAndMovesByRate() {
        val r = Rec(); val a = kde(r); a.hand = AirMouse.Hand.PORTRAIT
        val flat = doubleArrayOf(1.0, 0.0, 0.0, 0.0)
        a.start(flat, 0, 0)
        assertEquals(5000, r.x); assertEquals(5000, r.y)
        drive(a, flat, Z, 57.2958, 0.2)                 // 1 rad/s left for 0.2 s: dx = -1 * 0.036 * 10
        assertTrue(abs(r.x - 1400) < 30, "x ${r.x}")
        a.stop(); clock += 100_000; a.start(flat, 0, clock)           // a new press: the middle again
        assertEquals(5000, r.x)
        drive(a, flat, X, 28.6479, 0.2)                 // tilt up 0.5 rad/s: dy = -0.5 * 0.036 * 10 * 16/9
        assertTrue(abs(r.y - 1800) < 40, "y ${r.y}")
    }

    @Test fun kdeLaserEdgesFollowOrStick() {
        for (stick in listOf(false, true)) {
            val r = Rec(); val a = kde(r); a.hand = AirMouse.Hand.PORTRAIT
            a.edges = if (stick) AirMouse.Edges.STICK else AirMouse.Edges.FOLLOW
            val flat = doubleArrayOf(1.0, 0.0, 0.0, 0.0)
            a.start(flat, 0, 0)
            val q = drive(a, flat, Z, 57.2958, 0.4)        // far past the left edge
            assertEquals(0, r.x)
            drive(a, q, Z, -57.2958, 0.05)                  // a little back to the right
            if (stick) assertEquals(0, r.x, "stick: still at the edge") else assertTrue(r.x > 400, "follow: left the edge at once (${r.x})")
        }
    }

    @Test fun kdeAutoHandWorksUprightWhereBodyAxesDoNot() {
        val upright = rot(X, 85.0)                      // camera grip: the screen faces the user
        val body = Rec(); val a = kde(body); a.hand = AirMouse.Hand.PORTRAIT
        a.start(upright, 0, 0); drive(a, upright, Z, 57.2958, 0.2)
        val auto = Rec(); val b = kde(auto); b.hand = AirMouse.Hand.AUTO
        b.start(upright, 0, 0); drive(b, upright, Z, 57.2958, 0.2)
        assertTrue(abs(body.x - 5000) < 500, "KDE's body axes barely move upright (${body.x})")
        assertTrue(abs(auto.x - 1400) < 60, "gravity-referenced: full gain (${auto.x})")
        // landscape, tilted remote grip: AUTO still turns left to the left and ignores a twist
        val land = Q.mul(rot(Z, 0.0), rot(Y, -25.0))
        val l = Rec(); val c = kde(l); c.hand = AirMouse.Hand.AUTO
        c.start(land, 90, 0); drive(c, land, Z, 57.2958, 0.2, angle = 90)
        assertTrue(l.x < 1700, "landscape left (${l.x})")
        val tw = Rec(); val d = kde(tw); d.hand = AirMouse.Hand.AUTO
        d.start(grip, 0, 0)
        val aim = AirMouse.naturalAimDev(Q.rotInv(grip, Z), 0)
        drive(d, grip, Q.rot(grip, aim), 57.2958, 0.5)   // a twist about the line of sight
        assertTrue(abs(tw.x - 5000) < 60 && abs(tw.y - 5000) < 60, "twist: ${tw.x},${tw.y}")
    }

    @Test fun kdeMouseCurveAndDeadZone() {
        val r = Rec(); val a = kde(r, laser = false); a.hand = AirMouse.Hand.PORTRAIT
        val flat = doubleArrayOf(1.0, 0.0, 0.0, 0.0)
        a.start(flat, 0, 0)
        drive(a, flat, Z, 57.2958, 1.0)                 // 1 rad/s for 1 s: -70 px per 20 ms, 50 times
        assertTrue(abs(r.dx + 3500) < 80, "dx ${r.dx}")
        val r2 = Rec(); val b = kde(r2, laser = false); b.hand = AirMouse.Hand.PORTRAIT
        b.start(flat, 0, 0)
        drive(b, flat, Z, 0.17, 2.0)                    // 0.003 rad/s: 0.21 px per event, inside 0.25
        assertEquals(0, r2.dx)
        // g squared: twice the speed setting is four times the motion
        val r3 = Rec(); val c = kde(r3, laser = false); c.hand = AirMouse.Hand.PORTRAIT; c.speed = 32.0
        c.start(flat, 0, 0); drive(c, flat, Z, 57.2958, 1.0)
        assertTrue(abs(r3.dx + 14000) < 300, "dx ${r3.dx}")
        // landscape hand: tilting up is about the phone's -y
        val r4 = Rec(); val e = kde(r4, laser = false); e.hand = AirMouse.Hand.LANDSCAPE
        e.start(flat, 90, 0); drive(e, flat, doubleArrayOf(0.0, -1.0, 0.0), 57.2958, 0.2, angle = 90)
        assertTrue(r4.dy < -500, "landscape up: dy ${r4.dy}")
    }

    @Test fun recentreOffContinuesWhereTheDotWas() {
        val r = Rec(); val a = AirMouse(r); a.recenterOnPress = false; a.stabilization = AirMouse.Stabilization.OFF
        a.start(grip, 0, 0)
        hold(a, Q.mul(rot(Z, 6.0), grip))
        val x1 = r.x
        a.stop(3_000_000)
        a.start(grip, 0, 4_000_000)
        assertTrue(abs(r.x - x1) < 30, "continued at ${r.x}, was $x1")
    }
}
