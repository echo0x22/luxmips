// SPDX-License-Identifier: GPL-2.0-only
// The remote screen's custom views: D-pad, touchpad, laser clutch, level slider and tab strip.
package org.luxmips.link.app

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RadialGradient
import android.graphics.RectF
import android.graphics.Shader
import android.os.Bundle
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import android.view.accessibility.AccessibilityNodeInfo
import org.luxmips.link.R
import org.luxmips.link.remote.Dev
import org.luxmips.link.remote.Keys
import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.min

/** Key presses from the views; the activity sends them through [RemoteHub]. */
interface KeySink {
    fun down(d: Dev, code: Int)
    fun up(d: Dev, code: Int)
    fun tap(d: Dev, code: Int)
}

private fun View.d(v: Float) = Ui.dp(context, v)

/**
 * The D-pad as the projector's lens: an outer ring in Lux, an inner ring, OK in the middle and four
 * small chevrons. A pressed direction lights a ray from the inner ring to the rim (Beam, with the
 * menu's two faint strokes) and its chevron turns Amber. Tap an edge (held = held), or put a finger
 * in the middle and swipe (one step per ~17 % of the width; rest 450 ms to hold); a tap in the
 * middle is OK, held 160 ms is OK held.
 */
@SuppressLint("ClickableViewAccessibility")
class PadView(c: Context, private val keys: KeySink) : View(c) {
    private enum class Zone { OK, UP, DOWN, LEFT, RIGHT }
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    private val path = Path()
    private var lit: Zone? = null
    private var zone: Zone? = null
    private var mode = 0                     // 0 none, 1 edge, 2 pending OK, 3 OK held, 4 swipe, 5 swipe hold
    private var x0 = 0f; private var y0 = 0f; private var lx = 0f; private var ly = 0f
    private val okTimer = Runnable { if (mode == 2) { mode = 3; lit = Zone.OK; invalidate(); Ui.tick(this, true); keys.down(Dev.REMOTE, Keys.OK) } }
    private val stillTimer = Runnable { if (mode == 4) { mode = 5; zone?.let { lit = it; keys.down(Dev.REMOTE, code(it)) }; Ui.tick(this, true); invalidate() } }

    init {
        contentDescription = c.getString(R.string.a11y_dpad)
        importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_YES
    }

    private val a11y = listOf(Zone.UP to R.string.a11y_up, Zone.DOWN to R.string.a11y_down,
        Zone.LEFT to R.string.a11y_left, Zone.RIGHT to R.string.a11y_right, Zone.OK to R.string.ok)

    override fun onInitializeAccessibilityNodeInfo(info: AccessibilityNodeInfo) {
        super.onInitializeAccessibilityNodeInfo(info)
        for ((i, z) in a11y.withIndex()) info.addAction(AccessibilityNodeInfo.AccessibilityAction(0x7f000100 + i, context.getString(z.second)))
    }

    override fun performAccessibilityAction(action: Int, args: Bundle?): Boolean {
        val i = action - 0x7f000100
        if (i in a11y.indices) { keys.tap(Dev.REMOTE, code(a11y[i].first)); return true }
        return super.performAccessibilityAction(action, args)
    }

    private fun code(z: Zone) = when (z) { Zone.UP -> Keys.UP; Zone.DOWN -> Keys.DOWN; Zone.LEFT -> Keys.LEFT; Zone.RIGHT -> Keys.RIGHT; Zone.OK -> Keys.OK }

    private fun zoneAt(x: Float, y: Float): Zone {
        val dx = x - width / 2f; val dy = y - height / 2f
        if (hypot(dx, dy) < min(width, height) * 0.21f) return Zone.OK
        return if (abs(dx) > abs(dy)) (if (dx < 0) Zone.LEFT else Zone.RIGHT) else (if (dy < 0) Zone.UP else Zone.DOWN)
    }

    override fun onMeasure(w: Int, h: Int) {
        val s = min(MeasureSpec.getSize(w), d(340f).toInt())
        setMeasuredDimension(MeasureSpec.getSize(w), s)
    }

    override fun onDraw(cv: Canvas) {
        val cx = width / 2f; val cy = height / 2f; val r = min(cx, cy) * 0.92f
        val ri = r * 0.40f
        // a faint warm pool: soft light below
        p.style = Paint.Style.FILL
        p.shader = RadialGradient(cx, cy, r * 1.15f, 0x18FFB060, 0x00FFB060, Shader.TileMode.CLAMP)
        cv.drawCircle(cx, cy, r * 1.15f, p); p.shader = null
        // the lit ray of the pressed direction
        val z = lit
        if (z != null && z != Zone.OK) {
            val (ux, uy) = when (z) { Zone.UP -> 0f to -1f; Zone.DOWN -> 0f to 1f; Zone.LEFT -> -1f to 0f; else -> 1f to 0f }
            p.style = Paint.Style.STROKE; p.strokeCap = Paint.Cap.ROUND
            for ((w, a) in listOf(14f to 14, 7f to 36, 2.2f to 255)) {
                p.strokeWidth = d(w); p.color = (Ui.BEAM and 0x00FFFFFF) or (a shl 24)
                cv.drawLine(cx + ux * ri, cy + uy * ri, cx + ux * r, cy + uy * r, p)
            }
        }
        // rings
        p.style = Paint.Style.STROKE; p.strokeCap = Paint.Cap.ROUND
        p.strokeWidth = d(2.4f); p.color = Ui.LUX
        cv.drawCircle(cx, cy, r, p)
        if (z == Zone.OK) {
            p.style = Paint.Style.FILL; p.color = 0x2EF5A63C; cv.drawCircle(cx, cy, ri, p); p.style = Paint.Style.STROKE
        }
        p.strokeWidth = d(if (z == Zone.OK) 2.4f else 1.4f); p.color = if (z == Zone.OK) Ui.AMBER else 0x99FFD696.toInt()
        cv.drawCircle(cx, cy, ri, p)
        // chevrons on the cardinal points
        p.strokeWidth = d(2.2f); p.strokeJoin = Paint.Join.ROUND
        val m = (r + ri) / 2; val s = r * 0.075f
        for ((zz, dir, x, y) in listOf(Quad(Zone.UP, 0, cx, cy - m), Quad(Zone.DOWN, 1, cx, cy + m), Quad(Zone.LEFT, 2, cx - m, cy), Quad(Zone.RIGHT, 3, cx + m, cy))) {
            p.color = if (lit == zz) Ui.AMBER else Ui.DIM
            path.chevron(x, y, s, dir); cv.drawPath(path, p)
        }
        // OK
        p.style = Paint.Style.FILL; p.typeface = Ui.semi(context); p.textAlign = Paint.Align.CENTER
        p.textSize = d(17f); p.letterSpacing = 0.11f; p.color = if (z == Zone.OK) Ui.INK else Ui.LUX
        cv.drawText("OK", cx, cy + p.textSize * 0.36f, p)
    }

    private data class Quad(val z: Zone, val dir: Int, val x: Float, val y: Float)

    override fun onTouchEvent(e: MotionEvent): Boolean {
        val step = maxOf(40f, width * 0.17f)
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                x0 = e.x; y0 = e.y; lx = e.x; ly = e.y
                val z = zoneAt(e.x, e.y)
                zone = z
                if (z == Zone.OK) { mode = 2; postDelayed(okTimer, 160) }
                else { mode = 1; lit = z; Ui.tick(this); keys.down(Dev.REMOTE, code(z)) }
                invalidate()
            }
            MotionEvent.ACTION_MOVE -> {
                val dx = e.x - x0; val dy = e.y - y0
                if (mode == 1) {
                    val z = zoneAt(e.x, e.y)
                    if (z != Zone.OK && z != zone) {
                        zone?.let { keys.up(Dev.REMOTE, code(it)) }
                        zone = z; lit = z; Ui.tick(this); keys.down(Dev.REMOTE, code(z)); invalidate()
                    }
                } else if (mode == 2 && hypot(dx, dy) > 18 * resources.displayMetrics.density) {
                    removeCallbacks(okTimer)
                    mode = 4
                    val z = if (abs(dx) > abs(dy)) (if (dx < 0) Zone.LEFT else Zone.RIGHT) else (if (dy < 0) Zone.UP else Zone.DOWN)
                    zone = z; keys.tap(Dev.REMOTE, code(z)); flash(z); Ui.tick(this)
                    lx = e.x; ly = e.y
                } else if (mode == 4) {
                    val z = zone ?: return true
                    val horiz = z == Zone.LEFT || z == Zone.RIGHT
                    val dd = if (horiz) e.x - lx else e.y - ly
                    val sign = if (z == Zone.RIGHT || z == Zone.DOWN) 1 else -1
                    if (dd * sign > step) {
                        keys.tap(Dev.REMOTE, code(z)); flash(z); performHapticFeedback(HapticFeedbackConstants.CLOCK_TICK)
                        if (horiz) lx += sign * step else ly += sign * step
                    }
                    removeCallbacks(stillTimer); postDelayed(stillTimer, 450)
                }
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                removeCallbacks(okTimer); removeCallbacks(stillTimer)
                when (mode) {
                    2 -> if (e.actionMasked == MotionEvent.ACTION_UP) { keys.tap(Dev.REMOTE, Keys.OK); flash(Zone.OK); Ui.tick(this, true) }
                    3 -> keys.up(Dev.REMOTE, Keys.OK)
                    1, 5 -> zone?.let { keys.up(Dev.REMOTE, code(it)) }
                }
                mode = 0; lit = null; invalidate()
            }
        }
        return true
    }

    private fun flash(z: Zone) { lit = z; invalidate(); postDelayed({ if (mode != 1 && mode != 3 && mode != 5) { lit = null; invalidate() } }, 140) }
}

/**
 * Touchpad: an area marked only by four corner ticks, the finger leaving a soft pool of light. One
 * finger moves (with acceleration), a tap clicks, two fingers tap = right click and drag = wheel, a
 * long press starts a drag. Moves go out at most every 8 ms.
 */
@SuppressLint("ClickableViewAccessibility")
class TouchpadView(c: Context, private val keys: KeySink, private val move: (Int, Int) -> Unit, private val wheel: (Int) -> Unit) : View(c) {
    var speed = 16
    private var ax = 0f; private var ay = 0f; private var wy = 0f
    private var lastX = 0f; private var lastY = 0f; private var lastT = 0L
    private var t0 = 0L; private var moved = 0f; private var maxPointers = 0; private var drag = false
    private var spotX = -1f; private var spotY = -1f
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val flush = Runnable { send() }
    private var flushPosted = false
    private val longPress = Runnable {
        if (moved < 8 * resources.displayMetrics.density && maxPointers == 1) { drag = true; Ui.tick(this, true); keys.down(Dev.MOUSE, Keys.BTN_LEFT); invalidate() }
    }

    init { contentDescription = c.getString(R.string.touch_hint) }

    private fun send() {
        flushPosted = false
        val dx = ax.toInt(); val dy = ay.toInt()
        if (dx != 0 || dy != 0) { move(dx, dy); ax -= dx; ay -= dy }
    }

    override fun onDraw(cv: Canvas) {
        val w = width.toFloat(); val h = height.toFloat(); val k = d(22f); val i = d(2f)
        paint.style = Paint.Style.STROKE; paint.strokeWidth = d(2f); paint.strokeCap = Paint.Cap.ROUND
        paint.color = if (spotX >= 0) Ui.LUX else Ui.MUTE
        for ((x, y, sx, sy) in listOf(floatArrayOf(i, i, 1f, 1f), floatArrayOf(w - i, i, -1f, 1f), floatArrayOf(i, h - i, 1f, -1f), floatArrayOf(w - i, h - i, -1f, -1f)).map { Four(it[0], it[1], it[2], it[3]) }) {
            cv.drawLine(x, y, x + sx * k, y, paint); cv.drawLine(x, y, x, y + sy * k, paint)
        }
        if (spotX >= 0) {
            paint.style = Paint.Style.FILL
            val r = d(if (drag) 84f else 64f)
            paint.shader = RadialGradient(spotX, spotY, r, if (drag) 0x50F5A63C else 0x40FFD696, 0x00FFD696, Shader.TileMode.CLAMP)
            cv.drawCircle(spotX, spotY, r, paint); paint.shader = null
        }
    }

    private data class Four(val x: Float, val y: Float, val sx: Float, val sy: Float)

    override fun onTouchEvent(e: MotionEvent): Boolean {
        val n = e.pointerCount
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                parent?.requestDisallowInterceptTouchEvent(true)
                t0 = e.eventTime; moved = 0f; maxPointers = 1; drag = false
                lastX = e.x; lastY = e.y; lastT = e.eventTime
                postDelayed(longPress, 420)
            }
            MotionEvent.ACTION_POINTER_DOWN -> { maxPointers = maxOf(maxPointers, n); removeCallbacks(longPress); lastY = avgY(e) }
            MotionEvent.ACTION_MOVE -> {
                if (n >= 2) {
                    val y = avgY(e); wy += y - lastY; lastY = y
                    val stepPx = 26 * resources.displayMetrics.density
                    while (abs(wy) > stepPx) { val s = if (wy > 0) -1 else 1; wheel(s); wy += s * stepPx; performHapticFeedback(HapticFeedbackConstants.CLOCK_TICK) }
                    moved += 100f
                } else {
                    val dx = e.x - lastX; val dy = e.y - lastY
                    val dt = maxOf(1L, e.eventTime - lastT)
                    lastX = e.x; lastY = e.y; lastT = e.eventTime
                    moved += abs(dx) + abs(dy)
                    val density = resources.displayMetrics.density
                    val v = hypot(dx, dy) / density / dt
                    val k = speed / 10f * (1f + min(2.2f, v * 1.1f)) / density * 1.6f
                    ax += dx * k; ay += dy * k
                    if (!flushPosted) { flushPosted = true; postDelayed(flush, 8) }
                }
                spotX = e.x; spotY = e.y; invalidate()
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                removeCallbacks(longPress)
                send()
                spotX = -1f; invalidate()
                if (drag) { drag = false; keys.up(Dev.MOUSE, Keys.BTN_LEFT) }
                else if (e.actionMasked == MotionEvent.ACTION_UP && e.eventTime - t0 < 220 && moved < 10 * resources.displayMetrics.density) {
                    keys.tap(Dev.MOUSE, if (maxPointers >= 2) Keys.BTN_RIGHT else Keys.BTN_LEFT); Ui.tick(this)
                }
                wy = 0f
            }
        }
        return true
    }

    private fun avgY(e: MotionEvent): Float { var s = 0f; for (i in 0 until e.pointerCount) s += e.getY(i); return s / e.pointerCount }
}

/**
 * The air mouse's clutch: the projected picture as a 16:9 frame of hairlines and corner ticks;
 * hold (or tap, latched) and the red dot appears where the phone points.
 */
@SuppressLint("ClickableViewAccessibility")
class ClutchView(c: Context, private val onPress: (Boolean, Long) -> Unit) : View(c) {
    var active = false; set(v) { field = v; invalidate() }
    var dotX = 5000; var dotY = 5000
    /** Mouse mode: an arrow where the projector's pointer is, instead of the laser's red dot. */
    var arrow = false; set(v) { field = v; invalidate() }
    var label = ""
    private val arrowPath = android.graphics.Path()
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)

    override fun onMeasure(w: Int, h: Int) { val s = MeasureSpec.getSize(w); setMeasuredDimension(s, (s * 0.72f).toInt()) }

    override fun onDraw(cv: Canvas) {
        val pw = width * 0.86f; val ph = pw * 9 / 16
        val px = (width - pw) / 2; val py = d(10f)
        if (active) {
            p.style = Paint.Style.FILL
            p.shader = RadialGradient(width / 2f, py + ph / 2, pw * 0.7f, 0x1CFFD696, 0x00FFD696, Shader.TileMode.CLAMP)
            cv.drawRect(px, py, px + pw, py + ph, p); p.shader = null
        }
        p.style = Paint.Style.STROKE; p.strokeWidth = d(1f); p.color = Ui.LINE
        cv.drawRect(px, py, px + pw, py + ph, p)
        p.strokeWidth = d(2f); p.color = if (active) Ui.LUX else Ui.MUTE; p.strokeCap = Paint.Cap.ROUND
        val k = d(18f)
        for ((x, y, sx, sy) in listOf(Pt(px, py, 1f, 1f), Pt(px + pw, py, -1f, 1f), Pt(px, py + ph, 1f, -1f), Pt(px + pw, py + ph, -1f, -1f))) {
            cv.drawLine(x, y, x + sx * k, y, p); cv.drawLine(x, y, x, y + sy * k, p)
        }
        if (active && arrow) {
            val x = px + pw * dotX / 10000f; val y = py + ph * dotY / 10000f
            // the projector's arrow (luxmenu mkassets.py build_cursor): a dark kite in a light rim, tip at the pointer
            val s = d(20f) / 32.5f
            arrowPath.reset()
            arrowPath.moveTo(x, y); arrowPath.lineTo(x, y + 23.4f * s); arrowPath.lineTo(x + 12.7f * s, y + 31.4f * s)
            arrowPath.lineTo(x + 15.7f * s, y + 17f * s); arrowPath.close()
            p.style = Paint.Style.STROKE; p.strokeWidth = d(3.4f); p.strokeJoin = Paint.Join.ROUND; p.color = 0xFFE8E8E6.toInt()
            cv.drawPath(arrowPath, p)
            p.style = Paint.Style.FILL; p.color = 0xFF2E2F33.toInt(); cv.drawPath(arrowPath, p)
        } else if (active) {
            val x = px + pw * dotX / 10000f; val y = py + ph * dotY / 10000f
            p.style = Paint.Style.FILL
            p.shader = RadialGradient(x, y, d(16f), 0x90FF6054.toInt(), 0x00FF6054, Shader.TileMode.CLAMP)
            cv.drawCircle(x, y, d(16f), p); p.shader = null
            p.color = Ui.CAST; cv.drawCircle(x, y, d(4.5f), p)
        }
        p.style = Paint.Style.FILL; p.typeface = Ui.regular(context); p.textAlign = Paint.Align.CENTER
        p.textSize = d(16f); p.color = if (active) Ui.INK else Ui.DIM; p.letterSpacing = 0f
        cv.drawText(label, width / 2f, py + ph + d(36f), p)
    }

    private data class Pt(val x: Float, val y: Float, val sx: Float, val sy: Float)

    override fun onTouchEvent(e: MotionEvent): Boolean {
        when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> { parent?.requestDisallowInterceptTouchEvent(true); Ui.tick(this); onPress(true, e.eventTime) }
            MotionEvent.ACTION_UP -> onPress(false, e.eventTime)
            MotionEvent.ACTION_CANCEL -> onPress(false, -1)
        }
        return true
    }
}

/**
 * A level on a hairline: the track in Line, the part up to the value in Amber, a small Ink ring as
 * the thumb; [unity] marks a reference value (25 of 30 = 0 dB on the projector's volume).
 */
@SuppressLint("ClickableViewAccessibility")
class LevelView(c: Context, var min: Int = 0, var max: Int = 30, private val unity: Int = -1, private val onLevel: (Int) -> Unit) : View(c) {
    var level = 0; set(v) { field = v; invalidate() }
    var muted = false; set(v) { field = v; invalidate() }
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)

    init { isFocusable = true }

    override fun onMeasure(w: Int, h: Int) = setMeasuredDimension(MeasureSpec.getSize(w), d(48f).toInt())
    // right to left (Arabic): low at the right, as Android's own sliders
    private val rtl get() = layoutDirection == View.LAYOUT_DIRECTION_RTL
    private fun x(f: Float, pad: Float, w: Float) = if (rtl) pad + w * (1 - f) else pad + w * f

    override fun onDraw(cv: Canvas) {
        val y = height / 2f; val pad = d(12f); val w = width - 2 * pad
        val f = (level - min).toFloat() / maxOf(1, max - min)
        p.strokeCap = Paint.Cap.ROUND
        p.strokeWidth = d(1.2f); p.color = Ui.LINE; cv.drawLine(pad, y, pad + w, y, p)
        p.strokeWidth = d(2.6f); p.color = if (muted) Ui.MUTE else Ui.AMBER; cv.drawLine(x(0f, pad, w), y, x(f, pad, w), y, p)
        if (unity in min..max) {
            p.color = Ui.MUTE; p.strokeWidth = d(1.5f)
            val u = x((unity - min).toFloat() / (max - min), pad, w)
            cv.drawLine(u, y - d(8f), u, y + d(8f), p)
        }
        p.style = Paint.Style.FILL; p.color = Ui.WALL; cv.drawCircle(x(f, pad, w), y, d(9f), p)
        p.style = Paint.Style.STROKE; p.strokeWidth = d(2.2f); p.color = Ui.INK; cv.drawCircle(x(f, pad, w), y, d(8f), p)
        p.style = Paint.Style.FILL
    }
    override fun onTouchEvent(e: MotionEvent): Boolean {
        val pad = d(12f)
        val at = ((e.x - pad) / (width - 2 * pad)).coerceIn(0f, 1f)
        val l = min + ((if (rtl) 1 - at else at) * (max - min) + 0.5f).toInt()
        if (e.actionMasked == MotionEvent.ACTION_DOWN || e.actionMasked == MotionEvent.ACTION_MOVE) {
            parent?.requestDisallowInterceptTouchEvent(true)
            if (l != level) { level = l; muted = false; performHapticFeedback(HapticFeedbackConstants.CLOCK_TICK); onLevel(l) }
        }
        return true
    }
}

/**
 * The tab strip as the menu marks a destination: words only; the open one in SemiBold Ink with a
 * short tick of its spectrum colour above it, the others in Dim. Real text views (readable by
 * TalkBack and testable), on one hairline.
 */
class TabStrip(c: Context, names: List<String>, private val colors: List<Int>, private val onPick: (Int) -> Unit) : android.widget.LinearLayout(c) {
    private val views = ArrayList<android.widget.TextView>()
    var current = 0
        set(v) { field = v; mark() }
    private val line = Paint(Paint.ANTI_ALIAS_FLAG)
    private fun sp(v: Float) = android.util.TypedValue.applyDimension(android.util.TypedValue.COMPLEX_UNIT_SP, v, resources.displayMetrics).toInt()

    init {
        orientation = HORIZONTAL
        setWillNotDraw(false)
        for ((i, n) in names.withIndex()) {
            val t = Ui.text(c, n, Ui.T.SMALL, Ui.DIM).apply {
                gravity = android.view.Gravity.CENTER; maxLines = 1; setSingleLine(true)
                ellipsize = android.text.TextUtils.TruncateAt.END
                // a long name (Touchpad, ポインター, لوحة اللمس) shrinks to fit its fifth of the strip before it is cut
                setAutoSizeTextTypeUniformWithConfiguration(sp(10f), sp(Ui.T.SMALL.sp), 1, android.util.TypedValue.COMPLEX_UNIT_PX)
                minHeight = d(58f).toInt(); setPadding(d(2f).toInt(), d(8f).toInt(), d(2f).toInt(), d(8f).toInt())
                setOnClickListener { v -> if (i != current) { Ui.tick(v); current = i; onPick(i) } }
            }
            views.add(t)
            addView(t, android.widget.LinearLayout.LayoutParams(0, android.view.ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        }
        mark()
    }

    private fun mark() {
        for ((i, t) in views.withIndex()) {
            val on = i == current
            t.setTextColor(if (on) Ui.INK else Ui.DIM)
            t.typeface = if (on) Ui.semi(context) else Ui.regular(context)
            t.isSelected = on
        }
        invalidate()
    }

    override fun onDraw(cv: Canvas) {
        line.color = Ui.LINE; line.strokeWidth = d(1f)
        cv.drawLine(0f, 0f, width.toFloat(), 0f, line)
        val t = views.getOrNull(current) ?: return
        val cx = t.left + t.width / 2f
        line.color = colors[current]; line.strokeWidth = d(3f); line.strokeCap = Paint.Cap.ROUND
        cv.drawLine(cx - d(13f), d(1.5f), cx + d(13f), d(1.5f), line)
    }
}

@Suppress("unused") private val keepRectF = RectF()
