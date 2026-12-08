// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.util

/**
 * The encoder's bitrate, chosen from the network and kept up to date while casting.
 *
 * - Start: a quarter of the Wi-Fi link rate the phone reports (its PHY rate is several times what
 *   a crowded channel really carries), between [min] and [cap].
 * - Loss (the sink asks for a key frame after packets went missing, or our UDP sends back up):
 *   down to 70 % at once, and no increase for 4 s. The first 2 s are exempt: a sink that joins
 *   mid-frame asks for a key frame once without any loss.
 * - Calm: every 2 s without loss, up by 8 % (at least 0.25 Mbit/s), never above the cap.
 * - The cap follows the link: half the link rate, at most [maxCap] (720p60 needs no more).
 * - Two round trips in a row (the remote's ping) far above the best seen count as early congestion.
 *
 * Pure logic with an injected clock, so it is tested on the laptop; the app feeds it link rates,
 * loss and round trips, and applies [rate] to MediaCodec when [tick] says it changed.
 */
class AutoBitrate(
    private val min: Int = 1_500_000,
    private val maxCap: Int = 8_000_000,
    /** A manual limit (bit/s), or 0 for automatic. */
    var manualCap: Int = 0,
) {
    var rate = 5_000_000; private set
    var cap = maxCap; private set
    private var lossAt = Long.MIN_VALUE / 2
    private var raisedAt = 0L
    private var startedAt = Long.MIN_VALUE / 2
    private var bestRtt = Int.MAX_VALUE
    private var highRtts = 0
    var events = 0; private set

    /** The link rate in Mbit/s (Wi-Fi TX link speed); also sets the starting rate the first time. */
    fun link(mbps: Int, nowMs: Long, first: Boolean = false) {
        if (mbps <= 0) return
        val c = (mbps * 1_000_000L / 2).coerceIn(min.toLong(), maxCap.toLong()).toInt()
        cap = if (manualCap > 0) minOf(c, manualCap) else c
        if (first) { rate = (mbps * 1_000_000L / 4).coerceIn(min.toLong(), cap.toLong()).toInt(); raisedAt = nowMs; startedAt = nowMs }
        if (rate > cap) rate = cap
    }

    /** Packets were lost (an IDR request) or the socket pushed back. */
    fun loss(nowMs: Long) {
        events++
        if (nowMs - startedAt < 2000) return
        if (nowMs - lossAt < 500) return                  // one burst of loss, one step down
        lossAt = nowMs
        rate = maxOf(min, rate * 7 / 10)
    }

    /** A round trip to the projector in ms (from the remote's ping). */
    fun rtt(ms: Int, nowMs: Long) {
        if (ms <= 0) return
        if (ms < bestRtt) bestRtt = ms
        highRtts = if (ms > maxOf(60, bestRtt * 4)) highRtts + 1 else 0
        if (highRtts >= 2) { highRtts = 0; loss(nowMs) }   // one late ping is Wi-Fi power save, two are a queue
    }

    /** Call about once a second; true when [rate] changed and the encoder should get it. */
    fun tick(nowMs: Long): Boolean {
        val before = rate
        val limit = if (manualCap > 0) minOf(cap, manualCap) else cap
        if (rate > limit) rate = limit
        if (nowMs - lossAt >= 4000 && nowMs - raisedAt >= 2000 && rate < limit) {
            raisedAt = nowMs
            rate = minOf(limit, rate + maxOf(250_000, rate * 8 / 100))
        }
        return rate != before
    }
}
