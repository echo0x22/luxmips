// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.wfd

import org.luxmips.link.remote.Dev
import org.luxmips.link.remote.Keys
import org.luxmips.link.remote.LuxRemoteClient
import org.luxmips.link.util.Log
import java.io.IOException
import java.net.InetSocketAddress
import java.net.Socket

/**
 * One tap from the phone to the wall on a LuxMIPS projector. luxmiracast is an app (it owns the
 * screen while it runs), so its MS-MICE port is open only while it is in front, and it asks
 * "OK = allow, BACK = deny" for every source. With a paired remote the phone can do both steps
 * itself: open Apps > Miracast through the menu, and press OK when the question is up. Pairing
 * already lets this phone press any key, so this grants nothing new.
 */
class LuxMipsAssist(private val host: String, private val remote: LuxRemoteClient?, private val appId: String = "miracast.app") {
    companion object { private const val TAG = "LuxMipsAssist" }

    /** True when we opened the Miracast app (and should close it after the cast). */
    var openedByUs = false; private set

    fun miceOpen(timeoutMs: Int = 600): Boolean = try {
        Socket().use { it.connect(InetSocketAddress(host, MiceClient.PORT), timeoutMs); true }
    } catch (e: IOException) { false }

    /** Make sure the sink listens: open its app through the remote if needed. False if it never came up. */
    fun ensureSink(waitMs: Long = 9000): Boolean {
        if (miceOpen()) return true
        val r = remote ?: return false
        if (!r.isOpen) return false
        Log.i(TAG, "opening $appId on the projector")
        if (!r.launch(appId)) return false
        openedByUs = true
        val end = System.currentTimeMillis() + waitMs
        while (System.currentTimeMillis() < end) {
            Thread.sleep(300)
            if (miceOpen()) {
                Thread.sleep(400)                               // its idle screen is up; let it settle
                return true
            }
        }
        return false
    }

    /**
     * The question is on the wall: press OK, again every [everyMs] while the sink has not connected, at most
     * [tries] times. OK does nothing on luxmiracast's other screens, so an early or extra press is harmless;
     * with [onlyWhileSink] each press first checks that the Miracast app is still the one in front (its
     * MS-MICE port is open only then), so a press never lands in another app.
     */
    fun confirm(tries: Int = 2, firstMs: Long = 700, everyMs: Long = 2000, onlyWhileSink: Boolean = false, connected: () -> Boolean) {
        val r = remote ?: return
        Thread({
            try {
                Thread.sleep(firstMs)
                for (i in 0 until tries) {
                    if (connected() || !r.isOpen) return@Thread
                    if (onlyWhileSink && !miceOpen()) return@Thread
                    Log.i(TAG, "pressing OK on the projector")
                    r.tap(Dev.REMOTE, Keys.OK)
                    Thread.sleep(everyMs)
                }
            } catch (_: InterruptedException) { }
        }, "luxmips-confirm").apply { isDaemon = true; start() }
    }

    /** The phone's volume keys while casting: step the projector's volume (0..30, about 2.7 dB a step). */
    fun volumeStep(steps: Int) {
        val r = remote ?: return
        if (r.isOpen) r.volumeStep(steps)
    }

    /** After the cast: leave the Miracast app if we opened it, so the menu is back in front. */
    fun cleanup() {
        val r = remote ?: return
        if (!openedByUs || !r.isOpen) return
        Thread.sleep(800)                                        // it returns to its idle screen first
        r.requestState()
        Thread.sleep(300)
        val s = r.state
        // The front file names it "Miracast" (the app's Name=); anything else in front is not ours to close.
        if (s == null || (s.frontState == "app" && s.frontName.contains("miracast", ignoreCase = true))) r.closeFront()
        openedByUs = false
    }
}
