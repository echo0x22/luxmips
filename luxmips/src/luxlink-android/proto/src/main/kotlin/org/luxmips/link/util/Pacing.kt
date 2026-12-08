// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.util

/**
 * Frame pacing over a sliding window: frames per second and the distribution of intervals
 * between frames (a steady 60 fps is 16.7 ms every time; a late frame shows in p95/max).
 * Not thread-safe: one producer.
 */
class PacingStats(private val windowUs: Long = 1_000_000) {
    data class Window(
        val fps: Double, val frames: Int, val p50Ms: Double, val p95Ms: Double, val maxMs: Double,
        val lateFrames: Int, val bytes: Long, val keyFrames: Int, val latencyP50Ms: Double, val latencyMaxMs: Double,
    ) {
        val kbps get() = bytes * 8.0 / 1000.0
        override fun toString() = "%.1f fps, interval p50 %.1f p95 %.1f max %.1f ms, %d late, %.0f kbit/s, %d key, enc lat p50 %.1f max %.1f ms"
            .format(fps, p50Ms, p95Ms, maxMs, lateFrames, kbps, keyFrames, latencyP50Ms, latencyMaxMs)
    }

    private var start = -1L
    private var last = -1L
    private val intervals = ArrayList<Long>(256)
    private val latencies = ArrayList<Long>(256)
    private var frames = 0
    private var bytes = 0L
    private var keys = 0
    var totalFrames = 0L; private set
    var lastWindow: Window? = null; private set

    /** A frame at [tUs] (monotonic); [latencyUs] e.g. capture -> encoded. Returns a window when one completes. */
    fun frame(tUs: Long, size: Int = 0, key: Boolean = false, latencyUs: Long = -1, nominalFps: Int = 60): Window? {
        totalFrames++
        if (start < 0) start = tUs
        if (last >= 0) intervals.add(tUs - last)
        if (latencyUs >= 0) latencies.add(latencyUs)
        last = tUs
        frames++
        bytes += size
        if (key) keys++
        if (tUs - start < windowUs) return null
        val dt = (tUs - start).toDouble()
        val sorted = intervals.sorted()
        val lat = latencies.sorted()
        fun pct(l: List<Long>, p: Double) = if (l.isEmpty()) 0.0 else l[minOf(l.size - 1, (l.size * p).toInt())] / 1000.0
        val lateLimit = 1_500_000L / nominalFps                 // 1.5 frame periods
        val w = Window(
            fps = (frames - 1) * 1e6 / dt, frames = frames,
            p50Ms = pct(sorted, 0.5), p95Ms = pct(sorted, 0.95), maxMs = (sorted.lastOrNull() ?: 0) / 1000.0,
            lateFrames = sorted.count { it > lateLimit }, bytes = bytes * 1_000_000L / maxOf(1L, tUs - start),
            keyFrames = keys, latencyP50Ms = pct(lat, 0.5), latencyMaxMs = (lat.lastOrNull() ?: 0) / 1000.0,
        )
        lastWindow = w
        start = tUs
        frames = 1
        bytes = 0
        keys = 0
        intervals.clear()
        latencies.clear()
        return w
    }
}
