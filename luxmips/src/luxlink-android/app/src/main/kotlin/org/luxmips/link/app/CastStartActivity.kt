// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import org.luxmips.link.R
import android.Manifest
import android.app.Activity
import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.media.projection.MediaProjectionManager
import android.os.Build
import android.os.Bundle
import android.widget.Toast
import org.luxmips.link.select.Transport

/**
 * Invisible: asks for what a cast needs (sound capture, notifications, Android's screen-capture
 * consent), then hands the result to [CastService].
 */
class CastStartActivity : BaseActivity() {
    companion object {
        private const val REQ_PERM = 1
        private const val REQ_CAPTURE = 2

        fun start(c: Context, deviceKey: String, t: Transport) {
            c.startActivity(Intent(c, CastStartActivity::class.java).putExtra(CastService.EXTRA_DEVICE, deviceKey)
                .putExtra(CastService.EXTRA_TRANSPORT, t.id).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK))
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        // Sound capture and notifications are asked for once; after a "no" the cast simply goes
        // without them instead of asking before every cast.
        val want = ArrayList<String>()
        val noAudio = Build.VERSION.SDK_INT >= 29 && Prefs.audio != "off" && checkSelfPermission(Manifest.permission.RECORD_AUDIO) != PackageManager.PERMISSION_GRANTED
        if (noAudio && !Prefs.asked("audio")) want.add(Manifest.permission.RECORD_AUDIO)
        else if (noAudio) Toast.makeText(this, R.string.cast_audio_denied, Toast.LENGTH_LONG).show()
        if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED && !Prefs.asked("notifications"))
            want.add(Manifest.permission.POST_NOTIFICATIONS)
        if (!LanAccess.granted(this)) want.add(LanAccess.PERMISSION)
        val t = Transport.of(intent.getStringExtra(CastService.EXTRA_TRANSPORT))
        if ((t == Transport.MIRACAST_P2P || t == Transport.HCLINK_P2P)) {
            val p = if (Build.VERSION.SDK_INT >= 33) Manifest.permission.NEARBY_WIFI_DEVICES else Manifest.permission.ACCESS_FINE_LOCATION
            if (checkSelfPermission(p) != PackageManager.PERMISSION_GRANTED) want.add(p)
        }
        if (want.isEmpty()) capture() else requestPermissions(want.toTypedArray(), REQ_PERM)
    }

    override fun onRequestPermissionsResult(requestCode: Int, permissions: Array<out String>, grantResults: IntArray) {
        for (p in permissions) when (p) {
            Manifest.permission.RECORD_AUDIO -> Prefs.markAsked("audio")
            Manifest.permission.POST_NOTIFICATIONS -> Prefs.markAsked("notifications")
        }
        capture()       // without sound capture the cast is silent; without notifications it still runs
    }

    private fun capture() {
        val mpm = getSystemService(MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
        @Suppress("DEPRECATION")
        startActivityForResult(mpm.createScreenCaptureIntent(), REQ_CAPTURE)
    }

    @Deprecated("Activity result API without AndroidX")
    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQ_CAPTURE && resultCode == RESULT_OK && data != null) {
            val i = Intent(this, CastService::class.java)
                .putExtra(CastService.EXTRA_RESULT, resultCode)
                .putExtra(CastService.EXTRA_DATA, data)
                .putExtra(CastService.EXTRA_DEVICE, intent.getStringExtra(CastService.EXTRA_DEVICE))
                .putExtra(CastService.EXTRA_TRANSPORT, intent.getStringExtra(CastService.EXTRA_TRANSPORT))
            startForegroundService(i)
        } else if (requestCode == REQ_CAPTURE) {
            Toast.makeText(this, R.string.cast_no_permission, Toast.LENGTH_SHORT).show()
        }
        finish()
    }
}
