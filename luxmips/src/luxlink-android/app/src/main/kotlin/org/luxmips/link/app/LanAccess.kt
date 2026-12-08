// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.provider.Settings

/**
 * Access to the local network (https://developer.android.com/privacy-and-security/local-network-permission):
 *
 * - Android 8-16, and any app targeting below 37: open with INTERNET, nothing to ask.
 * - Android 17+ for apps targeting 37 (this one): every socket to a local address (mDNS, SSDP and
 *   other multicast, broadcast, unicast TCP and UDP, also "add by address") is blocked until the
 *   user grants ACCESS_LOCAL_NETWORK, a runtime permission in the Nearby devices group. UDP then
 *   fails with EPERM, TCP times out. Granting another permission of the group (Wi-Fi Direct's
 *   NEARBY_WIFI_DEVICES) also grants it.
 *
 * States for the UI: OK, ASK (never asked, or asked and the system will show the dialog again),
 * SETTINGS (denied for good: only the app's settings page can grant it now).
 */
object LanAccess {
    const val PERMISSION = "android.permission.ACCESS_LOCAL_NETWORK"
    const val REQUEST = 40
    enum class State { OK, ASK, SETTINGS }

    fun required() = Build.VERSION.SDK_INT >= 37

    fun granted(c: Context) = !required() || c.checkSelfPermission(PERMISSION) == PackageManager.PERMISSION_GRANTED

    fun state(a: Activity): State {
        if (granted(a)) return State.OK
        val asked = Prefs.lanAsked
        // After a denial the system shows the dialog again until the user picks "don't ask again"
        // (shouldShowRequestPermissionRationale turns false once it will not).
        return if (!asked || a.shouldShowRequestPermissionRationale(PERMISSION)) State.ASK else State.SETTINGS
    }

    fun request(a: Activity) {
        Prefs.lanAsked = true
        a.requestPermissions(arrayOf(PERMISSION), REQUEST)
    }

    fun openSettings(a: Activity) {
        a.startActivity(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.parse("package:" + a.packageName)))
    }
}
