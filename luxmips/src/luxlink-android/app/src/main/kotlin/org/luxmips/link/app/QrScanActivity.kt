// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.Manifest
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.Canvas
import android.graphics.ImageDecoder
import android.graphics.Matrix
import android.graphics.Paint
import android.graphics.Rect
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import androidx.camera.core.Camera
import androidx.camera.core.CameraSelector
import androidx.camera.core.FocusMeteringAction
import androidx.camera.core.ImageAnalysis
import androidx.camera.core.Preview
import androidx.camera.core.SurfaceOrientedMeteringPointFactory
import androidx.camera.core.resolutionselector.ResolutionSelector
import androidx.camera.core.resolutionselector.ResolutionStrategy
import androidx.camera.lifecycle.ProcessCameraProvider
import androidx.camera.view.PreviewView
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.LifecycleOwner
import androidx.lifecycle.LifecycleRegistry
import org.luxmips.link.R
import org.luxmips.link.app.Ui.T
import org.luxmips.link.app.Ui.dp
import org.luxmips.link.hclink.HcQr
import org.luxmips.link.remote.PairingUrl
import org.luxmips.link.remote.WebSocket
import org.luxmips.link.util.Json
import org.luxmips.link.util.str
import zxingcpp.BarcodeReader
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import kotlin.math.hypot

/**
 * Pairing in one step, and a scanner made for a code projected on a wall across a room.
 *
 * - When we know the projector it is asked to put its pairing code on its own screen (luxremote's
 *   "showcode": unauthenticated, once in 30 s, only while nothing plays; nothing secret crosses the
 *   network), and the camera is already running.
 * - CameraX (continuous autofocus by default) with 1920x1080 analysis frames, zxing-cpp with
 *   inverted codes, denoising (projector moire) and "found but not readable" results: a code that
 *   is seen but too small or unreadable makes the camera zoom in on the middle (up to 4x) and focus
 *   on it. Torch for a dark room. A screenshot or photo works too (gallery, or shared to LuxLink).
 * - What was found is said in words (our pairing link, a HiChip receiver's code, something else);
 *   on success a confirming vibration and the screen closes itself.
 * - No camera error ends the screen: the link can always be typed or pasted.
 */
class QrScanActivity : BaseActivity(), LifecycleOwner {
    /** The main thread as an Executor (Context.getMainExecutor is API 28; Android 8 needs this). */
    private lateinit var title: TextView
    private lateinit var allowRow: View
    private var askedCamera = false

    private val uiExecutor = java.util.concurrent.Executor { LinkApp.main.post(it) }

    companion object {
        const val EXTRA_TEXT = "text"
        const val EXTRA_HOST = "host"
        private const val REQ_CAM = 1
        private const val REQ_IMAGE = 2
    }

    private val registry = LifecycleRegistry(this)
    override fun getLifecycle(): Lifecycle = registry

    private lateinit var preview: PreviewView
    private lateinit var note: TextView
    private lateinit var found: TextView
    private lateinit var torchRow: LinearLayout
    private val analysis = Executors.newSingleThreadExecutor()
    private val reader = BarcodeReader(BarcodeReader.Options().apply {
        formats = setOf(BarcodeReader.Format.QR_CODE)
        tryHarder = true; tryInvert = true; tryDenoise = true; tryDownscale = true; returnErrors = true
    })
    @Volatile private var done = false
    private var host: String? = null
    private var provider: ProcessCameraProvider? = null
    private var camera: Camera? = null
    private var torch = false
    private var zoom = 1f
    private var lastZoomAt = 0L
    private var seenSince = 0L

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        registry.handleLifecycleEvent(Lifecycle.Event.ON_CREATE)
        host = intent.getStringExtra(EXTRA_HOST)
        val root = FrameLayout(this).apply { setBackgroundColor(Ui.WALL) }
        preview = PreviewView(this).apply { scaleType = PreviewView.ScaleType.FILL_CENTER; implementationMode = PreviewView.ImplementationMode.COMPATIBLE }
        root.addView(preview, FrameLayout.LayoutParams(-1, -1))
        root.addView(Viewfinder(), FrameLayout.LayoutParams(-1, -1))
        val panel = Ui.col(this).apply {
            setPadding(dp(24), dp(40), dp(24), dp(18))
            background = android.graphics.drawable.GradientDrawable(android.graphics.drawable.GradientDrawable.Orientation.BOTTOM_TOP,
                intArrayOf(0xF5050403.toInt(), 0xEB050403.toInt(), 0x00050403))
        }
        title = Ui.text(this, getString(R.string.scan_title), T.TITLE)
        panel.addView(title)
        note = Ui.text(this, getString(if (host != null) R.string.scan_asking else R.string.scan_where), T.LIST, Ui.DIM)
        panel.addView(note, Ui.lp(top = dp(8)))
        found = Ui.text(this, "", T.LIST, Ui.LUX, semiBold = true).apply { visibility = View.GONE }
        panel.addView(found, Ui.lp(top = dp(8)))
        allowRow = Ui.action(this, getString(R.string.scan_allow_camera), null, lit = true) { allowCamera() }
        allowRow.visibility = View.GONE
        panel.addView(allowRow, Ui.lp(top = dp(6)))
        torchRow = Ui.action(this, getString(R.string.scan_torch), null, value = getString(R.string.off), chevron = false) { toggleTorch() }
        torchRow.visibility = View.GONE
        panel.addView(torchRow, Ui.lp(top = dp(6)))
        if (host != null) panel.addView(Ui.action(this, getString(R.string.scan_show_again), null) { askProjector() })
        panel.addView(Ui.action(this, getString(R.string.scan_from_image), getString(R.string.scan_from_image_sub)) { pickImage() })
        panel.addView(Ui.action(this, getString(R.string.scan_type_link), null) { typeLink() })
        root.addView(panel, FrameLayout.LayoutParams(-1, -2, Gravity.BOTTOM))
        setContentView(root)
        Ui.edgeToEdge(this, panel)
        if (host != null) askProjector()
        // Debug builds only: decode a picture from the app's own files (tools/qa: the image path
        // without the system photo picker).
        if (applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE != 0)
            intent.getStringExtra("qa_image")?.let { decodeImage(Uri.fromFile(java.io.File(filesDir, it))) }
        // A picture shared to LuxLink ("Share" from the gallery or a screenshot).
        if (intent.action == Intent.ACTION_SEND) {
            @Suppress("DEPRECATION")
            val u = if (Build.VERSION.SDK_INT >= 33) intent.getParcelableExtra(Intent.EXTRA_STREAM, Uri::class.java) else intent.getParcelableExtra(Intent.EXTRA_STREAM)
            if (u != null) decodeImage(u)
        }
    }

    /** Corner ticks where the code should go (Lux); Amber while a code is in sight. */
    private inner class Viewfinder : View(this) {
        var seen = false
        val p = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE; strokeCap = Paint.Cap.ROUND }
        override fun onDraw(c: Canvas) {
            val s = minOf(width, height) * 0.64f; val l = (width - s) / 2; val t = height * 0.30f - s / 2; val k = s * 0.14f
            p.strokeWidth = Ui.dp(context, 3f); p.color = if (seen) Ui.AMBER else Ui.LUX
            for (q in listOf(floatArrayOf(l, t, 1f, 1f), floatArrayOf(l + s, t, -1f, 1f), floatArrayOf(l, t + s, 1f, -1f), floatArrayOf(l + s, t + s, -1f, -1f))) {
                c.drawLine(q[0], q[1], q[0] + q[2] * k, q[1], p); c.drawLine(q[0], q[1], q[0], q[1] + q[3] * k, p)
            }
        }
    }

    private val finder get() = (preview.parent as ViewGroup).getChildAt(1) as Viewfinder

    // ---------------------------------------------------------------- the projector shows its code
    private fun askProjector() {
        val h = host ?: return
        note.text = getString(R.string.scan_asking)
        Thread {
            val answer = try {
                val ws = WebSocket.connect(h, PairingUrl.DEFAULT_PORT, timeoutMs = 4000)
                try {
                    ws.readTimeoutMs = 4000
                    var res = "none"
                    while (true) {
                        val f = ws.read() as? WebSocket.Frame.Text ?: break
                        val m = Json.obj(f.text)
                        when (m.str("t")) {
                            "hello" -> ws.sendText("showcode")
                            "codeshown" -> { res = "shown"; break }
                            "codebusy" -> { res = m.str("text"); break }
                        }
                    }
                    res
                } finally { ws.close() }
            } catch (e: Exception) { "none" }
            runOnUiThread {
                if (isFinishing) return@runOnUiThread
                note.text = getString(when (answer) {
                    "shown" -> R.string.scan_shown
                    "wait" -> R.string.scan_wait
                    "busy" -> R.string.scan_busy
                    else -> R.string.scan_unreachable
                })
            }
        }.start()
    }

    // ---------------------------------------------------------------- camera
    override fun onStart() {
        super.onStart()
        registry.handleLifecycleEvent(Lifecycle.Event.ON_START)
        if (checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED) { cameraState(true); startCamera() }
        else if (!done && !askedCamera) { askedCamera = true; requestPermissions(arrayOf(Manifest.permission.CAMERA), REQ_CAM) }
        else cameraState(false)
    }

    override fun onResume() { super.onResume(); registry.handleLifecycleEvent(Lifecycle.Event.ON_RESUME) }
    override fun onPause() { registry.handleLifecycleEvent(Lifecycle.Event.ON_PAUSE); super.onPause() }
    override fun onStop() { registry.handleLifecycleEvent(Lifecycle.Event.ON_STOP); super.onStop() }
    override fun onDestroy() {
        registry.handleLifecycleEvent(Lifecycle.Event.ON_DESTROY)
        try { provider?.unbindAll() } catch (_: Exception) { }
        analysis.shutdown()
        super.onDestroy()
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        if (requestCode != REQ_CAM) return
        if (grantResults.firstOrNull() == PackageManager.PERMISSION_GRANTED) { cameraState(true); startCamera() } else cameraState(false)
    }

    /** Without the camera: say so, offer to allow it, and leave the image and link ways in front. */
    private fun cameraState(ok: Boolean) {
        title.text = getString(if (ok) R.string.scan_title else R.string.scan_no_camera_permission)
        allowRow.visibility = if (ok) View.GONE else View.VISIBLE
        finder.visibility = if (ok) View.VISIBLE else View.INVISIBLE
    }

    private fun allowCamera() {
        if (shouldShowRequestPermissionRationale(Manifest.permission.CAMERA)) requestPermissions(arrayOf(Manifest.permission.CAMERA), REQ_CAM)
        else startActivity(Intent(android.provider.Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:$packageName")))
    }

    private fun startCamera() {
        val future = try { ProcessCameraProvider.getInstance(this) } catch (e: Exception) { note.text = getString(R.string.scan_camera_failed); return }
        future.addListener({
            try {
                val p = future.get()
                provider = p
                if (registry.currentState == Lifecycle.State.DESTROYED) return@addListener
                val sel = ResolutionSelector.Builder().setResolutionStrategy(
                    ResolutionStrategy(android.util.Size(1920, 1080), ResolutionStrategy.FALLBACK_RULE_CLOSEST_HIGHER_THEN_LOWER)).build()
                val pv = Preview.Builder().build().also { it.surfaceProvider = preview.surfaceProvider }
                val an = ImageAnalysis.Builder().setResolutionSelector(sel).setBackpressureStrategy(ImageAnalysis.STRATEGY_KEEP_ONLY_LATEST).build()
                an.setAnalyzer(analysis) { img ->
                    try {
                        if (done) return@setAnalyzer
                        val res = try { reader.read(img) } catch (e: Throwable) { emptyList() }
                        val ok = res.firstOrNull { it.error == null && !it.text.isNullOrEmpty() }
                        if (ok != null) { done = true; runOnUiThread { recognised(ok.text ?: "") }; return@setAnalyzer }
                        val seen = res.firstOrNull()
                        runOnUiThread { finder.seen = seen != null; finder.invalidate() }
                        if (seen != null) helpCamera(seen.position, img.width, img.height)
                    } catch (e: Exception) {
                    } finally { img.close() }
                }
                p.unbindAll()
                val cam = if (p.hasCamera(CameraSelector.DEFAULT_BACK_CAMERA)) CameraSelector.DEFAULT_BACK_CAMERA else CameraSelector.DEFAULT_FRONT_CAMERA
                val c = p.bindToLifecycle(this, cam, pv, an)
                camera = c
                if (c.cameraInfo.hasFlashUnit()) torchRow.visibility = View.VISIBLE
            } catch (e: Exception) {
                android.util.Log.w("LuxLink/Scan", "camera: $e")
                note.text = getString(R.string.scan_camera_failed)
            }
        }, uiExecutor)
    }

    /**
     * A code is in sight but not read: zoom in a step when it fills less than a quarter of the frame
     * (a wall across the room), and focus on it. Zoom is centred, so the text asks to centre it.
     */
    private fun helpCamera(pos: BarcodeReader.Position, w: Int, h: Int) {
        val c = camera ?: return
        val now = System.currentTimeMillis()
        if (seenSince == 0L) seenSince = now
        val size = hypot((pos.topRight.x - pos.topLeft.x).toDouble(), (pos.topRight.y - pos.topLeft.y).toDouble())
        val frac = size / minOf(w, h)
        val cx = (pos.topLeft.x + pos.bottomRight.x) / 2f / w; val cy = (pos.topLeft.y + pos.bottomRight.y) / 2f / h
        if (now - lastZoomAt < 700) return
        lastZoomAt = now
        runOnUiThread {
            try {
                val f = SurfaceOrientedMeteringPointFactory(1f, 1f)
                c.cameraControl.startFocusAndMetering(FocusMeteringAction.Builder(f.createPoint(cx, cy)).setAutoCancelDuration(2, TimeUnit.SECONDS).build())
                val max = minOf(4f, c.cameraInfo.zoomState.value?.maxZoomRatio ?: 1f)
                if (frac < 0.25 && zoom < max) {
                    zoom = minOf(max, zoom * 1.4f)
                    c.cameraControl.setZoomRatio(zoom)
                    note.text = getString(R.string.scan_zooming)
                } else if (now - seenSince > 2500) note.text = getString(R.string.scan_hold_still)
            } catch (_: Exception) { }
        }
    }

    private fun toggleTorch() {
        val c = camera ?: return
        torch = !torch
        try { c.cameraControl.enableTorch(torch) } catch (_: Exception) { torch = false }
        Ui.setActionValue(torchRow, getString(if (torch) R.string.on else R.string.off))
    }

    // ---------------------------------------------------------------- pictures and typing
    private fun pickImage() {
        @Suppress("DEPRECATION")
        startActivityForResult(Intent(Intent.ACTION_GET_CONTENT).setType("image/*").addCategory(Intent.CATEGORY_OPENABLE), REQ_IMAGE)
    }

    @Deprecated("Activity result API without AndroidX")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQ_IMAGE && resultCode == RESULT_OK) data?.data?.let { decodeImage(it) }
    }

    /** A screenshot or a photo: tried as it is, then at half size (a large photo of a small code reads better smaller). */
    private fun decodeImage(u: Uri) {
        note.text = getString(R.string.scan_reading_image)
        Thread {
            val text = try {
                val bmp: Bitmap = if (Build.VERSION.SDK_INT >= 28) ImageDecoder.decodeBitmap(ImageDecoder.createSource(contentResolver, u)) { d, _, _ ->
                    d.allocator = ImageDecoder.ALLOCATOR_SOFTWARE
                } else contentResolver.openInputStream(u)!!.use { BitmapFactory.decodeStream(it) }
                readBitmap(bmp)
            } catch (e: Exception) { android.util.Log.w("LuxLink/Scan", "image: $e"); null }
            runOnUiThread { if (text != null) recognised(text) else note.text = getString(R.string.scan_image_none) }
        }.start()
    }

    private fun readBitmap(b0: Bitmap): String? {
        // zxing-cpp reads ARGB_8888 (and A8) bitmaps; a palette PNG or a 565 photo decodes otherwise
        var b = if (b0.config == Bitmap.Config.ARGB_8888) b0 else b0.copy(Bitmap.Config.ARGB_8888, false)
        for (i in 0 until 3) {
            val r = try { reader.read(b, Rect(0, 0, b.width, b.height), 0) } catch (e: Throwable) { android.util.Log.w("LuxLink/Scan", "read: $e"); emptyList() }
            r.firstOrNull { it.error == null && !it.text.isNullOrEmpty() }?.let { return it.text }
            if (b.width < 600) break
            b = Bitmap.createBitmap(b, 0, 0, b.width, b.height, Matrix().apply { setScale(0.5f, 0.5f) }, true)
        }
        return null
    }

    private fun typeLink() {
        val f = Ui.field(this, "http://luxmips.local/#t=…", uri = true)
        Ui.sheet(this, getString(R.string.scan_type_link), getString(R.string.scan_type_link_sub)) { c, d ->
            c.addView(f, Ui.lp(top = dp(6)))
            c.addView(Ui.action(this, getString(R.string.ok), null, lit = true) {
                val t = f.text.toString().trim()
                if (PairingUrl.parse(t) != null || HcQr.parse(t) != null) { d.dismiss(); recognised(t) } else f.error = getString(R.string.qr_unknown)
            }, Ui.lp(top = dp(12)))
            c.addView(Ui.action(this, getString(R.string.cancel), null, chevron = false) { d.dismiss() })
        }
        f.requestFocus()
    }

    // ---------------------------------------------------------------- what was found
    /** Say what the code is; ours and HiChip's close the screen after a moment, anything else does not. */
    private fun recognised(text: String) {
        val p = PairingUrl.parse(text)
        val h = HcQr.parse(text)
        android.util.Log.i("LuxLink/Scan", "found: " + when { p != null -> "pairing link for ${p.host}"; h != null -> "receiver code"; else -> "other text" })
        found.visibility = View.VISIBLE
        when {
            p != null -> found.text = getString(R.string.scan_found_luxmips, p.host.removeSuffix(".local"))
            h != null -> found.text = getString(R.string.scan_found_hichip, h.name.ifEmpty { h.ssid })
            else -> {
                found.text = getString(R.string.scan_found_other, text.take(60))
                found.setTextColor(Ui.DIM)
                done = false
                return
            }
        }
        done = true
        Ui.tick(found, strong = true)
        found.postDelayed({
            setResult(RESULT_OK, Intent().putExtra(EXTRA_TEXT, text))
            if (intent.action == Intent.ACTION_SEND) startActivity(Intent(this, MainActivity::class.java).putExtra(EXTRA_TEXT, text))
            finish()
        }, 700)
    }
}
