// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.animation.ValueAnimator
import android.annotation.SuppressLint
import android.app.Activity
import android.app.Dialog
import android.content.Context
import android.graphics.Canvas
import android.graphics.ColorFilter
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Path
import android.graphics.PixelFormat
import android.graphics.RadialGradient
import android.graphics.Rect
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.Drawable
import android.os.Build
import android.os.VibrationEffect
import android.os.Vibrator
import android.os.VibratorManager
import android.provider.Settings
import android.text.InputType
import android.util.TypedValue
import android.view.Gravity
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.Window
import android.view.WindowInsets
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import kotlin.math.cos
import kotlin.math.sin

/**
 * The projector menu's design language (docs/linux/ui/LUXMENU_DESIGN.md, "Prism") on the phone:
 * a dark room with one lamp on. Nothing is a panel or a card; everything is a word, a hairline, a
 * ring or a little light. Type carries the page (Inter 420/620, Adwaita Mono for addresses and
 * numbers); Amber marks only what is active; the spectrum is a signal colour per destination.
 */
object Ui {
    // Palette (design §6)
    const val WALL = 0xFF050403.toInt()
    const val INK = 0xFFFFF0DA.toInt()
    const val BEAM = 0xFFFFF4E4.toInt()
    const val LUX = 0xFFFFD696.toInt()
    const val AMBER = 0xFFF5A63C.toInt()
    const val DIM = 0xFFBEAC94.toInt()
    const val MUTE = 0xFF948572.toInt()
    const val LINE = 0xFF463D33.toInt()
    // Spectrum (§6.1), one wavelength per destination, as signal colours only.
    const val CAST = 0xFFFF6054.toInt()
    const val HDMI = 0xFFFFBE5C.toInt()
    const val MEDIA = 0xFF78E4A0.toInt()
    const val APPS = 0xFF60AAFF.toInt()
    const val SETTINGS = 0xFFAC7CFF.toInt()
    const val TERM = 0xFF68D6CE.toInt()
    val SPECTRUM = intArrayOf(CAST, HDMI, MEDIA, APPS, SETTINGS)
    // Older names still used by a few views.
    const val EMBER = WALL
    const val RED = CAST
    const val GREEN = MEDIA
    const val BLUE = APPS
    const val CYAN = TERM

    private var regular: Typeface? = null
    private var semi: Typeface? = null
    private var light: Typeface? = null
    private var mono: Typeface? = null

    private fun inter(c: Context, wght: Int): Typeface = try {
        Typeface.Builder(c.assets, "fonts/inter.ttf").setFontVariationSettings("'wght' $wght").build()
    } catch (e: Exception) { Typeface.DEFAULT }

    fun regular(c: Context) = regular ?: inter(c, 420).also { regular = it }
    fun semi(c: Context) = semi ?: inter(c, 620).also { semi = it }
    fun light(c: Context) = light ?: inter(c, 250).also { light = it }
    fun mono(c: Context) = mono ?: (try { Typeface.createFromAsset(c.assets, "fonts/mono.ttf") } catch (e: Exception) { Typeface.MONOSPACE }).also { mono = it }

    fun dp(c: Context, v: Float) = TypedValue.applyDimension(TypedValue.COMPLEX_UNIT_DIP, v, c.resources.displayMetrics)
    fun Context.dp(v: Int) = dp(this, v.toFloat()).toInt()

    /** Type scale for a phone held at reading distance, in the menu's proportions (Hero : Title : Row : Small). */
    enum class T(val sp: Float, val semiBold: Boolean, val color: Int) {
        HERO(32f, true, INK), TITLE(24f, true, INK), ROW(19f, false, INK), LIST(16.5f, false, DIM),
        SMALL(14.5f, false, DIM), MICRO(12f, true, MUTE)
    }

    fun text(c: Context, s: CharSequence = "", t: T = T.LIST, color: Int = t.color, semiBold: Boolean = t.semiBold) = TextView(c).apply {
        text = s
        // paragraphs run in the app language's direction: in Arabic a Latin name (luxmips, HiChip-5G)
        // starts at the right like the words around it, instead of following its own first letter
        textDirection = View.TEXT_DIRECTION_LOCALE
        setTextSize(TypedValue.COMPLEX_UNIT_SP, t.sp)
        setTextColor(color)
        typeface = if (semiBold) semi(c) else regular(c)
        setLineSpacing(0f, if (t == T.SMALL || t == T.LIST) 1.18f else 1.08f)
        includeFontPadding = false
    }

    fun monoText(c: Context, s: CharSequence = "", sp: Float = 15f, color: Int = DIM) = TextView(c).apply {
        text = s; setTextSize(TypedValue.COMPLEX_UNIT_SP, sp); setTextColor(color); typeface = mono(c); includeFontPadding = false
        fontFeatureSettings = "tnum"
    }

    /** Micro capitals, the menu's key-legend and group style: only for physical key names and group names. */
    fun caps(c: Context, s: CharSequence, color: Int = MUTE) = text(c, s.toString().uppercase(), T.MICRO, color).apply { letterSpacing = 0.11f }

    fun col(c: Context) = LinearLayout(c).apply { orientation = LinearLayout.VERTICAL }
    fun row(c: Context, gravity: Int = Gravity.CENTER_VERTICAL) = LinearLayout(c).apply { orientation = LinearLayout.HORIZONTAL; this.gravity = gravity }

    fun lp(w: Int = ViewGroup.LayoutParams.MATCH_PARENT, h: Int = ViewGroup.LayoutParams.WRAP_CONTENT, weight: Float = 0f,
           top: Int = 0, bottom: Int = 0, start: Int = 0, end: Int = 0) =
        LinearLayout.LayoutParams(w, h, weight).apply { topMargin = top; bottomMargin = bottom; marginStart = start; marginEnd = end }

    // ---------------------------------------------------------------- the light under a row
    /**
     * The focus rule of the menu (§7) for touch: every row stands on a hairline; the row that matters
     * now (and any row under a finger) stands on a lit line with a plate of light rising from it.
     */
    class RowLight(private val c: Context, var lit: Boolean, var chevron: Boolean, var accent: Int = BEAM) : Drawable() {
        private val p = Paint(Paint.ANTI_ALIAS_FLAG)
        private var pressed = false
        var inset = 0f
        override fun isStateful() = true
        override fun onStateChange(state: IntArray): Boolean {
            val now = state.contains(android.R.attr.state_pressed)
            if (now != pressed) { pressed = now; invalidateSelf(); return true }
            return false
        }
        override fun draw(cv: Canvas) {
            val b = bounds
            val y = b.bottom - dp(c, 1f)
            if (pressed) { p.style = Paint.Style.FILL; p.shader = null; p.color = 0x14FFD696; cv.drawRect(b, p) }
            p.style = Paint.Style.STROKE; p.shader = null; p.strokeCap = Paint.Cap.BUTT
            // right to left (Arabic): the line ends, and the chevron points, at the left
            val rtl = layoutDirection == View.LAYOUT_DIRECTION_RTL
            val start = if (rtl) b.right - inset else b.left + inset
            val end = if (rtl) b.left.toFloat() else b.right.toFloat()
            val toEnd = if (rtl) -1f else 1f
            if (lit) {
                // the row that matters now: a 2 dp line of its light, ending in a point (the menu's focus line)
                p.strokeWidth = dp(c, 2f); p.color = accent
                cv.drawLine(start, y, end - toEnd * dp(c, 6f), y, p)
                p.style = Paint.Style.FILL; cv.drawCircle(end - toEnd * dp(c, 3f), y, dp(c, 3f), p)
            } else {
                p.strokeWidth = dp(c, 1f); p.color = LINE
                cv.drawLine(start, y, end, y, p)
            }
            val on = lit || pressed
            if (chevron) {
                p.style = Paint.Style.STROKE; p.strokeWidth = dp(c, 2f); p.strokeCap = Paint.Cap.ROUND
                p.color = if (on) LUX else MUTE
                val cx = end - toEnd * dp(c, 8f); val cy = b.exactCenterY() - dp(c, 2f); val s = toEnd * dp(c, 5f)
                cv.drawLine(cx - s, cy - s, cx, cy, p); cv.drawLine(cx, cy, cx - s, cy + s, p)
            }
        }
        override fun setAlpha(alpha: Int) {}
        override fun setColorFilter(colorFilter: ColorFilter?) {}
        @Deprecated("Deprecated in Java") override fun getOpacity() = PixelFormat.TRANSLUCENT
    }

    /**
     * An action as a line of type: the label (Row size), an optional line under it in Dim, an
     * optional value on the right; a hairline below, lit when [lit] (the next thing to do).
     */
    fun action(c: Context, label: CharSequence, sub: CharSequence? = null, lit: Boolean = false, value: CharSequence? = null,
               chevron: Boolean = true, accent: Int = LUX, valueColor: Int = DIM, onClick: (View) -> Unit): LinearLayout {
        val r = col(c)
        val top = row(c)
        val l = text(c, label, T.ROW, if (lit) INK else INK, semiBold = lit)
        top.addView(l, lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        if (value != null) top.addView(text(c, value, T.LIST, valueColor).apply { tag = "value"; maxLines = 1 },
            lp(ViewGroup.LayoutParams.WRAP_CONTENT, start = c.dp(12), end = if (chevron) c.dp(22) else 0))
        r.addView(top)
        if (sub != null) r.addView(text(c, sub, T.SMALL, DIM).apply { tag = "sub"; maxLines = 3; ellipsize = android.text.TextUtils.TruncateAt.END },
            lp(top = c.dp(4), end = if (chevron) c.dp(26) else 0))
        r.setPaddingRelative(0, c.dp(18), if (chevron && value == null) c.dp(24) else 0, c.dp(18))
        r.minimumHeight = c.dp(64)
        r.background = RowLight(c, lit, chevron, accent)
        r.isClickable = true; r.isFocusable = true
        r.contentDescription = listOfNotNull(label, sub, value).joinToString(". ")
        r.setOnClickListener { tick(it); onClick(it) }
        return r
    }

    fun setActionValue(row: View, value: CharSequence, color: Int? = null) {
        val v = row.findViewWithTag<TextView>("value") ?: return
        val old = v.text.toString()
        v.text = value; if (color != null) v.setTextColor(color)
        row.contentDescription = row.contentDescription?.toString()?.let { d -> if (old.isNotEmpty() && d.endsWith(old)) d.dropLast(old.length) + value else d }
    }
    fun setActionSub(row: View, sub: CharSequence) { (row.findViewWithTag<TextView>("sub"))?.text = sub }

    /** One option of a picker: its name, its stored value and, when it needs one, a line saying what it does. */
    data class Option(val label: String, val value: String, val sub: String? = null)

    /**
     * A setting with a few values, as the menu shows it: the name on the left, the chosen value on
     * the right in Lux. A tap opens a sheet with every option on its own line (long Russian names
     * never squeeze), the chosen one marked with the Amber point.
     */
    fun picker(a: Activity, label: String, options: List<Option>, chosen: String, sub: String? = null, onPick: (String) -> Unit): LinearLayout {
        var cur = chosen
        fun name(v: String) = options.firstOrNull { it.value == v }?.label ?: options.first().label
        val row = action(a, label, sub, value = name(cur), valueColor = LUX) {}
        row.setOnClickListener { v ->
            tick(v)
            sheet(a, label, null) { c, d ->
                // a long list (the 26 languages) scrolls under the title, opened at the chosen option
                val box = if (options.size > 8) col(a) else c
                var chosenView: View? = null
                for (o in options) box.addView(option(a, o, o.value == cur) { cur = o.value; setActionValue(row, o.label); onPick(o.value); d.dismiss() }
                    .also { if (o.value == cur) chosenView = it })
                if (box !== c) {
                    val s = scroller(a, box)
                    c.addView(s, lp(top = a.dp(8)))
                    s.post { chosenView?.let { v -> s.scrollTo(0, (v.top - a.dp(56)).coerceAtLeast(0)) } }
                }
            }
        }
        return row
    }

    private fun option(c: Context, o: Option, on: Boolean, onClick: () -> Unit): View {
        val r = row(c, Gravity.TOP)
        r.addView(View(c).apply { background = Dot(c, if (on) AMBER else 0) }, LinearLayout.LayoutParams(c.dp(8), c.dp(8)).apply { topMargin = c.dp(9); marginEnd = c.dp(16) })
        val t = col(c)
        t.addView(text(c, o.label, T.ROW, if (on) INK else DIM, semiBold = on))
        if (o.sub != null) t.addView(text(c, o.sub, T.SMALL, MUTE), lp(top = c.dp(4)))
        r.addView(t, lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        r.setPadding(0, c.dp(15), 0, c.dp(15)); r.minimumHeight = c.dp(56)
        r.background = RowLight(c, false, false)
        r.isClickable = true; r.isSelected = on
        r.contentDescription = listOfNotNull(o.label, o.sub).joinToString(". ")
        r.setOnClickListener { tick(it); onClick() }
        return r
    }

    /**
     * Two or three short words side by side (a mode switch): the chosen one in SemiBold Ink over a
     * short Amber line, the others in Dim. One line each, never wrapped.
     */
    fun segments(c: Context, options: List<Pair<String, String>>, chosen: String, onPick: (String) -> Unit): LinearLayout {
        val r = row(c)
        val views = ArrayList<TextView>()
        fun mark(v: String) = views.forEachIndexed { i, t ->
            val on = options[i].second == v
            t.setTextColor(if (on) INK else DIM); t.typeface = if (on) semi(c) else regular(c); t.isSelected = on
            t.background = if (on) Underline(c, AMBER) else Underline(c, LINE)
        }
        for ((label, value) in options) {
            val t = text(c, label, T.LIST).apply {
                gravity = Gravity.CENTER; maxLines = 1; isSingleLine = true; ellipsize = android.text.TextUtils.TruncateAt.END
                setPadding(c.dp(4), c.dp(14), c.dp(4), c.dp(14)); minHeight = c.dp(52)
                setOnClickListener { tick(it); mark(value); onPick(value) }
            }
            views.add(t); r.addView(t, lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        }
        mark(chosen)
        return r
    }

    class Underline(private val c: Context, private val color: Int) : Drawable() {
        private val p = Paint(Paint.ANTI_ALIAS_FLAG)
        override fun draw(cv: Canvas) {
            val y = bounds.bottom - dp(c, 1f)
            p.color = color; p.strokeWidth = dp(c, if (color == LINE) 1f else 2f)
            cv.drawLine(bounds.left.toFloat(), y, bounds.right.toFloat(), y, p)
        }
        override fun setAlpha(alpha: Int) {}
        override fun setColorFilter(colorFilter: ColorFilter?) {}
        @Deprecated("Deprecated in Java") override fun getOpacity() = PixelFormat.TRANSLUCENT
    }

    /** A group's name over its rows (the menu's group line): SemiBold Lux, with air above it. */
    fun group(c: Context, s: CharSequence) = text(c, s, T.SMALL, LUX, semiBold = true).apply { setPadding(0, c.dp(30), 0, c.dp(2)) }

    /** A scrolling page whose content fades out at its edges instead of being cut by a hard line. */
    fun scroller(c: Context, content: View) = android.widget.ScrollView(c).apply {
        addView(content); isVerticalScrollBarEnabled = false; isVerticalFadingEdgeEnabled = true; setFadingEdgeLength(c.dp(28))
        overScrollMode = View.OVER_SCROLL_NEVER
    }

    /** Kept for single-line choices elsewhere: now a picker-free column of options (see [picker]). */
    fun choices(c: Context, options: List<Pair<String, String>>, chosen: String, onPick: (String) -> Unit): LinearLayout {
        val r = col(c)
        val views = ArrayList<View>()
        fun build(v: String) { r.removeAllViews(); for ((label, value) in options) r.addView(option(c, Option(label, value), value == v) { build(value); onPick(value) }) }
        build(chosen)
        return r
    }

    class Dot(private val c: Context, private val color: Int) : Drawable() {
        private val p = Paint(Paint.ANTI_ALIAS_FLAG)
        init { setBounds(0, 0, c.dp(8), c.dp(8)) }
        override fun draw(cv: Canvas) {
            if (color == 0) { p.style = Paint.Style.STROKE; p.strokeWidth = dp(c, 1.2f); p.color = LINE }
            else { p.style = Paint.Style.FILL; p.color = color }
            cv.drawCircle(bounds.exactCenterX(), bounds.exactCenterY(), dp(c, 3.5f), p)
        }
        override fun setAlpha(alpha: Int) {}
        override fun setColorFilter(colorFilter: ColorFilter?) {}
        @Deprecated("Deprecated in Java") override fun getOpacity() = PixelFormat.TRANSLUCENT
    }

    /**
     * A key legend as the menu draws them in its hint line: an outlined box with the key's name in
     * micro capitals. Pressed: the outline lights Amber. Pressed and released with the finger.
     */
    @SuppressLint("ClickableViewAccessibility")
    fun legend(c: Context, name: String, label: String? = null, down: () -> Unit, up: () -> Unit): View {
        // A keyboard key keeps its name in micro capitals (ESC, TAB); a remote key says what it does, in words.
        val word = label ?: name
        val caps = label == null
        val box = object : View(c) {
            val p = Paint(Paint.ANTI_ALIAS_FLAG)
            override fun onDraw(cv: Canvas) {
                val on = isPressed
                val r = RectF(dp(c, 1f), dp(c, 1f), width - dp(c, 1f), height - dp(c, 1f))
                if (on) { p.style = Paint.Style.FILL; p.color = 0x24F5A63C; cv.drawRoundRect(r, dp(c, 10f), dp(c, 10f), p) }
                p.style = Paint.Style.STROKE; p.strokeWidth = dp(c, 1.2f); p.color = if (on) AMBER else LINE
                cv.drawRoundRect(r, dp(c, 10f), dp(c, 10f), p)
                p.style = Paint.Style.FILL; p.color = if (on) INK else BEAM; p.typeface = semi(c)
                p.textSize = dp(c, if (caps) 13f else 14.5f); p.letterSpacing = if (caps) 0.1f else 0f; p.textAlign = Paint.Align.CENTER
                var s = if (caps) word.uppercase() else word
                val room = width - dp(c, 12f)
                while (p.measureText(s) > room && p.textSize > dp(c, 9f)) p.textSize -= dp(c, 0.5f)
                if (p.measureText(s) > room) s = android.text.TextUtils.ellipsize(s, android.text.TextPaint(p), room, android.text.TextUtils.TruncateAt.END).toString()
                val fm = p.fontMetrics
                cv.drawText(s, width / 2f, height / 2f - (fm.ascent + fm.descent) / 2, p)
            }
            override fun setPressed(pressed: Boolean) { super.setPressed(pressed); invalidate() }
            override fun onMeasure(w: Int, h: Int) = setMeasuredDimension(MeasureSpec.getSize(w), c.dp(54))
        }
        box.contentDescription = word
        box.isClickable = true
        box.setOnTouchListener { v, e ->
            when (e.actionMasked) {
                MotionEvent.ACTION_DOWN -> { v.isPressed = true; tick(v); down() }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> { if (v.isPressed) { v.isPressed = false; up() } }
            }
            true
        }
        return box
    }

    /** A text field: no box, one hairline that lights Amber while you type. */
    fun field(c: Context, hint: String, uri: Boolean = false) = EditText(c).apply {
        this.hint = hint
        setTextSize(TypedValue.COMPLEX_UNIT_SP, 17f); typeface = if (uri) mono(c) else regular(c)
        setTextColor(INK); setHintTextColor(MUTE)
        inputType = if (uri) InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI else InputType.TYPE_CLASS_TEXT
        setPadding(0, c.dp(14), 0, c.dp(14))
        background = object : Drawable() {
            val p = Paint(Paint.ANTI_ALIAS_FLAG)
            override fun draw(cv: Canvas) {
                p.color = if (isFocused) AMBER else LINE; p.strokeWidth = dp(c, if (isFocused) 2f else 1f)
                val y = bounds.bottom - dp(c, 1f); cv.drawLine(bounds.left.toFloat(), y, bounds.right.toFloat(), y, p)
            }
            override fun setAlpha(alpha: Int) {}
            override fun setColorFilter(colorFilter: ColorFilter?) {}
            @Deprecated("Deprecated in Java") override fun getOpacity() = PixelFormat.TRANSLUCENT
        }
        setOnFocusChangeListener { v, _ -> v.background.invalidateSelf() }
    }

    /** The screen title with the short tick of its destination colour under it (as the menu's Settings header). */
    fun title(c: Context, s: CharSequence, color: Int): LinearLayout = col(c).apply {
        addView(text(c, s, T.TITLE))
        addView(View(c).apply { background = ColorDrawable(color) }, LinearLayout.LayoutParams(c.dp(26), c.dp(3)).apply { topMargin = c.dp(8) })
    }

    /** "lux link": the wordmark as the menu sets "lux mips" (semibold Ink, then regular Dim). */
    fun wordmark(c: Context) = row(c, Gravity.BOTTOM).apply {
        layoutDirection = View.LAYOUT_DIRECTION_LTR          // a name: "luxlink" in every language
        addView(text(c, "lux", T.TITLE, INK, semiBold = true))
        addView(text(c, "link", T.TITLE, DIM, semiBold = false))
    }

    // ---------------------------------------------------------------- feedback and windows
    fun tick(v: View, strong: Boolean = false) {
        if (!Prefs.haptics) return
        v.performHapticFeedback(if (Build.VERSION.SDK_INT >= 30) (if (strong) HapticFeedbackConstants.CONFIRM else HapticFeedbackConstants.KEYBOARD_TAP)
            else if (strong) HapticFeedbackConstants.LONG_PRESS else HapticFeedbackConstants.KEYBOARD_TAP)
    }

    fun buzz(c: Context, ms: Long) {
        if (!Prefs.haptics) return
        try {
            val v: Vibrator = if (Build.VERSION.SDK_INT >= 31) (c.getSystemService(Context.VIBRATOR_MANAGER_SERVICE) as VibratorManager).defaultVibrator
                else @Suppress("DEPRECATION") (c.getSystemService(Context.VIBRATOR_SERVICE) as Vibrator)
            if (Build.VERSION.SDK_INT >= 29) v.vibrate(VibrationEffect.createPredefined(when {
                ms >= 20 -> VibrationEffect.EFFECT_HEAVY_CLICK; ms >= 10 -> VibrationEffect.EFFECT_CLICK; else -> VibrationEffect.EFFECT_TICK }))
            else v.vibrate(VibrationEffect.createOneShot(ms, 60))
        } catch (_: Exception) { }
    }

    fun reducedMotion(c: Context) = try {
        Settings.Global.getFloat(c.contentResolver, Settings.Global.ANIMATOR_DURATION_SCALE, 1f) == 0f
    } catch (e: Exception) { false }

    /**
     * Edge to edge (enforced from Android 15 for targetSdk 35+, no opt-out from 16): the window
     * draws behind the bars and [root] pads itself for bars, cutout and keyboard.
     */
    fun edgeToEdge(a: Activity, root: View) {
        val w = a.window
        if (Build.VERSION.SDK_INT < 35) {
            if (Build.VERSION.SDK_INT >= 30) @Suppress("DEPRECATION") w.setDecorFitsSystemWindows(false)
            else @Suppress("DEPRECATION") {
                w.decorView.systemUiVisibility = View.SYSTEM_UI_FLAG_LAYOUT_STABLE or View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN or View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
            }
        }
        if (Build.VERSION.SDK_INT >= 29) w.isNavigationBarContrastEnforced = false
        val l = root.paddingLeft; val t = root.paddingTop; val r = root.paddingRight; val b = root.paddingBottom
        root.setOnApplyWindowInsetsListener { v, ins ->
            if (Build.VERSION.SDK_INT >= 30) {
                val i = ins.getInsets(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout() or WindowInsets.Type.ime())
                v.setPadding(l + i.left, t + i.top, r + i.right, b + i.bottom)
            } else @Suppress("DEPRECATION") {
                v.setPadding(l + ins.systemWindowInsetLeft, t + ins.systemWindowInsetTop, r + ins.systemWindowInsetRight, b + ins.systemWindowInsetBottom)
            }
            ins
        }
        root.requestApplyInsets()
    }

    /** One readable column on tablets, foldables and desktop windows (orientation locks are ignored there). */
    class MaxWidth(c: Context, private val maxDp: Int = 560) : FrameLayout(c) {
        override fun onMeasure(w: Int, h: Int) {
            val max = dp(context, maxDp.toFloat()).toInt()
            val width = MeasureSpec.getSize(w) - paddingLeft - paddingRight
            val side = if (width > max) (width - max) / 2 else 0
            for (i in 0 until childCount) (getChildAt(i).layoutParams as? LayoutParams)?.apply { leftMargin = side; rightMargin = side }
            super.onMeasure(w, h)
        }
    }

    fun constrained(c: Context, content: View, maxDp: Int = 560): View = MaxWidth(c, maxDp).apply {
        addView(content, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
    }

    /**
     * A question or a short form from the bottom of the screen: the Wall, a hairline on top, a title,
     * words, and actions as lines (no Material dialog).
     */
    fun sheet(a: Activity, title: String, body: CharSequence?, build: (LinearLayout, Dialog) -> Unit): Dialog {
        val d = Dialog(a)
        d.requestWindowFeature(Window.FEATURE_NO_TITLE)
        val c = col(a).apply { setPadding(a.dp(24), a.dp(22), a.dp(24), a.dp(24)) }
        c.background = object : Drawable() {
            val p = Paint(Paint.ANTI_ALIAS_FLAG)
            override fun draw(cv: Canvas) {
                p.color = WALL; p.style = Paint.Style.FILL
                cv.drawRect(bounds, p)
                p.shader = LinearGradient(0f, 0f, 0f, dp(a, 80f), 0x14FFD696, 0x00FFD696, Shader.TileMode.CLAMP)
                cv.drawRect(bounds.left.toFloat(), 0f, bounds.right.toFloat(), dp(a, 80f), p); p.shader = null
                p.color = LUX; p.strokeWidth = dp(a, 1.5f)
                cv.drawLine(bounds.left.toFloat(), 0f, bounds.right.toFloat(), 0f, p)
            }
            override fun setAlpha(alpha: Int) {}
            override fun setColorFilter(colorFilter: ColorFilter?) {}
            @Deprecated("Deprecated in Java") override fun getOpacity() = PixelFormat.OPAQUE
        }
        c.addView(text(a, title, T.TITLE))
        if (body != null) c.addView(text(a, body, T.LIST, DIM), lp(top = a.dp(10), bottom = a.dp(6)))
        build(c, d)
        d.setContentView(constrained(a, c))
        d.window?.apply {
            setBackgroundDrawable(ColorDrawable(0))
            setLayout(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT)
            setGravity(Gravity.BOTTOM)
            setDimAmount(0.72f)
        }
        d.show()
        return d
    }
}

/**
 * The lens and its light: the app's one picture, the projector's own mark made to say what happens.
 * The lens sits on the text column and throws its light to the right, as the projector does.
 * IDLE: a dim lens, no light. READY: the lens lit, a soft cone of light leaving it.
 * BUSY: a pulse runs out along the cone. CASTING: the light leaves as the spectrum, the centre Amber.
 */
class LensView(c: Context) : View(c) {
    enum class State { IDLE, READY, BUSY, CASTING }
    var state = State.IDLE
        set(v) { if (v != field) { field = v; restart() } }
    private val p = Paint(Paint.ANTI_ALIAS_FLAG)
    private val path = Path()
    private var phase = 0f
    private var anim: ValueAnimator? = null

    init { importantForAccessibility = IMPORTANT_FOR_ACCESSIBILITY_NO }

    override fun onMeasure(w: Int, h: Int) = setMeasuredDimension(MeasureSpec.getSize(w), Ui.dp(context, 128f).toInt())

    private fun restart() {
        anim?.cancel()
        if ((state == State.BUSY || state == State.CASTING) && !Ui.reducedMotion(context) && isAttachedToWindow) {
            anim = ValueAnimator.ofFloat(0f, 1f).apply {
                duration = if (state == State.BUSY) 1400 else 4200
                // Casting breathes three times and then rests: an endless animation costs battery for
                // as long as the screen is on and keeps accessibility services from ever seeing it idle.
                repeatCount = if (state == State.BUSY) ValueAnimator.INFINITE else 2
                interpolator = null
                addUpdateListener { phase = it.animatedValue as Float; invalidate() }
                start()
            }
        }
        invalidate()
    }

    override fun onAttachedToWindow() { super.onAttachedToWindow(); restart() }
    override fun onDetachedFromWindow() { anim?.cancel(); super.onDetachedFromWindow() }

    override fun onDraw(cv: Canvas) {
        val d = Ui.dp(context, 1f)
        val r = 38 * d
        val cx = r + 2 * d
        val cy = height / 2f
        val on = state != State.IDLE
        val x0 = cx + r * 0.62f
        val x1 = width.toFloat()
        // the cone of light: from the inner ring to the right edge, fading as it goes
        if (state == State.READY || state == State.BUSY) {
            path.reset()
            path.moveTo(x0, cy - r * 0.42f); path.lineTo(x1, cy - height * 0.40f)
            path.lineTo(x1, cy + height * 0.40f); path.lineTo(x0, cy + r * 0.42f); path.close()
            p.style = Paint.Style.FILL
            p.shader = LinearGradient(x0, cy, x1, cy, 0x2EFFD696, 0x00FFD696, Shader.TileMode.CLAMP)
            cv.drawPath(path, p)
            p.style = Paint.Style.STROKE; p.strokeWidth = d
            p.shader = LinearGradient(x0, cy, x1, cy, 0x80FFD696.toInt(), 0x00FFD696, Shader.TileMode.CLAMP)
            cv.drawLine(x0, cy - r * 0.42f, x1, cy - height * 0.40f, p)
            cv.drawLine(x0, cy + r * 0.42f, x1, cy + height * 0.40f, p)
            p.shader = null
        }
        if (state == State.BUSY) {
            val x = x0 + (x1 - x0) * phase
            val hh = r * 0.42f + (height * 0.40f - r * 0.42f) * phase
            p.style = Paint.Style.STROKE; p.strokeWidth = 2 * d; p.strokeCap = Paint.Cap.ROUND
            p.color = (Ui.BEAM and 0x00FFFFFF) or (((1 - phase) * 200).toInt() shl 24)
            cv.drawLine(x, cy - hh, x, cy + hh, p)
        }
        // the spectrum leaving the lens while casting: five soft rays, slowly breathing
        if (state == State.CASTING) {
            val len = x1 - x0
            for ((i, col) in Ui.SPECTRUM.withIndex()) {
                val ang = Math.toRadians((-20 + i * 10).toDouble())
                val x2 = (x0 + len * cos(ang)).toFloat(); val y2 = (cy + len * sin(ang)).toFloat()
                val br = 0.75f + 0.25f * sin((phase * 2 * Math.PI + i).toFloat())
                p.style = Paint.Style.STROKE; p.strokeCap = Paint.Cap.ROUND
                p.shader = LinearGradient(x0, cy, x2, y2, (col and 0x00FFFFFF) or ((110 * br).toInt() shl 24), col and 0x00FFFFFF, Shader.TileMode.CLAMP)
                p.strokeWidth = 7 * d; cv.drawLine(x0, cy, x2, y2, p)
                p.strokeWidth = 1.6f * d; cv.drawLine(x0, cy, x2, y2, p)
                p.shader = null
            }
        }
        // the lens: the body (Wall, so the light starts behind it), outer ring, inner ring, a point
        p.shader = null; p.style = Paint.Style.FILL; p.color = Ui.WALL
        cv.drawCircle(cx, cy, r, p)
        if (on) {
            p.shader = RadialGradient(cx, cy, r, 0x1FFFD696, 0x00FFD696, Shader.TileMode.CLAMP)
            cv.drawCircle(cx, cy, r, p); p.shader = null
        }
        p.style = Paint.Style.STROKE
        p.strokeWidth = 2.5f * d; p.color = if (on) Ui.LUX else Ui.MUTE
        cv.drawCircle(cx, cy, r, p)
        p.strokeWidth = 1.2f * d; p.color = if (on) 0x99FFD696.toInt() else Ui.LINE
        cv.drawCircle(cx, cy, r * 0.62f, p)
        p.style = Paint.Style.FILL; p.color = if (state == State.CASTING) Ui.AMBER else if (on) Ui.BEAM else Ui.MUTE
        cv.drawCircle(cx, cy, 3.5f * d, p)
    }
}

/** Shared paint helpers for the custom views. */
internal fun Path.chevron(cx: Float, cy: Float, s: Float, dir: Int) {
    reset()
    when (dir) {
        0 -> { moveTo(cx - s, cy + s / 2); lineTo(cx, cy - s / 2); lineTo(cx + s, cy + s / 2) }   // up
        1 -> { moveTo(cx - s, cy - s / 2); lineTo(cx, cy + s / 2); lineTo(cx + s, cy - s / 2) }   // down
        2 -> { moveTo(cx + s / 2, cy - s); lineTo(cx - s / 2, cy); lineTo(cx + s / 2, cy + s) }   // left
        else -> { moveTo(cx - s / 2, cy - s); lineTo(cx + s / 2, cy); lineTo(cx - s / 2, cy + s) } // right
    }
}

@Suppress("unused") private val keepRect = Rect()
