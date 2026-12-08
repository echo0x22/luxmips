// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.content.Context
import android.hardware.Sensor
import android.hardware.SensorEvent
import android.hardware.SensorEventListener
import android.hardware.SensorManager
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.view.WindowManager
import org.luxmips.link.air.AirMouse
import org.luxmips.link.air.Q
import org.luxmips.link.remote.Dev
import org.luxmips.link.remote.Keys

/**
 * The native air mouse: the game rotation vector (gyroscope + accelerometer, no magnetometer:
 * indoors a compass jumps near the projector's speaker and the wiring) gives the attitude, the
 * calibrated gyroscope the rates, both at the sensor's fastest rate on a thread of their own. The
 * maths is [AirMouse] (the web remote's, tested on the laptop); messages go straight from the
 * sensor thread to the socket, never through the UI thread.
 */
class AirController(private val ctx: Context, private val onUi: (AirMouse) -> Unit) : SensorEventListener {
    private val sm = ctx.getSystemService(Context.SENSOR_SERVICE) as SensorManager
    private val grv: Sensor? = sm.getDefaultSensor(Sensor.TYPE_GAME_ROTATION_VECTOR) ?: sm.getDefaultSensor(Sensor.TYPE_ROTATION_VECTOR)
    private val gyro: Sensor? = sm.getDefaultSensor(Sensor.TYPE_GYROSCOPE)
    private var thread: HandlerThread? = null
    private var handler: Handler? = null
    @Volatile private var q: DoubleArray? = null
    private var rate: DoubleArray? = null
    private var lastNs = 0L
    private var nEv = 0
    private var tEv = 0L
    @Volatile var eventsPerSecond = 0; private set
    private var uiAt = 0L

    // Never on the calling thread: a mode switch from the UI may flush a move (network on the main
    // thread would crash); the remote's own single I/O thread keeps the order.
    val air = AirMouse(object : AirMouse.Output {
        override fun laser(x: Int, y: Int) = RemoteHub.send { it.laser(x, y) }
        override fun laserOff() = RemoteHub.send { it.laserOff() }
        override fun move(dx: Int, dy: Int) = RemoteHub.send { it.move(dx, dy) }
    })

    val available get() = grv != null

    fun listen(on: Boolean) {
        if (on && thread == null) {
            val t = HandlerThread("air-sensors", android.os.Process.THREAD_PRIORITY_DISPLAY).apply { start() }
            thread = t
            handler = Handler(t.looper)
            grv?.let { sm.registerListener(this, it, SensorManager.SENSOR_DELAY_FASTEST, handler) }
            gyro?.let { sm.registerListener(this, it, SensorManager.SENSOR_DELAY_FASTEST, handler) }
        } else if (!on && thread != null) {
            sm.unregisterListener(this)
            handler?.post { air.stop() }
            thread?.quitSafely()
            thread = null; handler = null; q = null
        }
    }

    private fun angle(): Int {
        @Suppress("DEPRECATION")
        val r = (ctx.getSystemService(Context.WINDOW_SERVICE) as WindowManager).defaultDisplay.rotation
        return r * 90
    }

    /** A press came before the sensors' first sample: start on that sample. */
    @Volatile private var startWhenReady = false

    /** On, or about to be: what the pad shows (never its own guess, which went out of step). */
    val engaged get() = air.active || startWhenReady

    /** Press (true) or release; on a quick release in Pointer mode, a click. */
    fun press(down: Boolean, latched: Boolean) {
        val h = handler ?: return
        h.post {
            val now = System.nanoTime() / 1000
            if (down) {
                if (latched && engaged) { startWhenReady = false; air.stop(now); return@post }
                begin(now)
            } else if (!latched) {
                startWhenReady = false
                if (air.stop(now) && air.mode == AirMouse.Mode.POINTER) RemoteHub.send { it.tap(Dev.MOUSE, Keys.BTN_LEFT) }
            }
        }
    }

    private fun begin(now: Long) {
        val qq = q
        if (qq == null) { startWhenReady = true; return }
        startWhenReady = false
        // Mouse: the projector's arrow starts in the middle, so it shows at once and the pad agrees with it
        if (air.mode == AirMouse.Mode.POINTER && air.recenterOnPress) { RemoteHub.send { it.center() }; air.centerPointer() }
        air.start(qq, angle(), now)
    }

    fun cancel() { handler?.post { startWhenReady = false; air.stop() } }

    fun recenter() {
        handler?.post {
            if (air.mode == AirMouse.Mode.POINTER) { RemoteHub.send { it.center() }; air.centerPointer(); onUi(air) }
            q?.let { air.recenter(it, angle()) }
        }
    }

    override fun onSensorChanged(e: SensorEvent) {
        when (e.sensor.type) {
            Sensor.TYPE_GAME_ROTATION_VECTOR, Sensor.TYPE_ROTATION_VECTOR -> {
                val qa = FloatArray(4)
                SensorManager.getQuaternionFromVector(qa, e.values)      // w, x, y, z: device -> world
                val qq = Q.norm(doubleArrayOf(qa[0].toDouble(), qa[1].toDouble(), qa[2].toDouble(), qa[3].toDouble()))
                q = qq
                if (startWhenReady) begin(e.timestamp / 1000)
                val dt = if (lastNs == 0L) 1.0 / 200 else ((e.timestamp - lastNs) / 1e9).coerceIn(0.001, 0.05)
                lastNs = e.timestamp
                nEv++
                val nowMs = e.timestamp / 1_000_000
                if (tEv == 0L) tEv = nowMs else if (nowMs - tEv >= 1000) { eventsPerSecond = nEv; nEv = 0; tEv = nowMs }
                air.update(qq, rate, dt, e.timestamp / 1000, angle())
                if (nowMs - uiAt >= 33) { uiAt = nowMs; onUi(air) }
            }
            Sensor.TYPE_GYROSCOPE -> {
                val k = 180.0 / Math.PI
                rate = doubleArrayOf(e.values[0] * k, e.values[1] * k, e.values[2] * k)
            }
        }
    }

    override fun onAccuracyChanged(sensor: Sensor?, accuracy: Int) {}

    @Suppress("unused") private val sdk = Build.VERSION.SDK_INT
}
