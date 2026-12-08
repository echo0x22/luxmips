// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.app.LocaleManager
import android.content.Intent
import android.os.Build
import android.os.Bundle
import android.os.LocaleList
import android.view.View
import android.view.ViewGroup
import android.widget.LinearLayout
import org.luxmips.link.R
import org.luxmips.link.app.Ui.Option
import org.luxmips.link.app.Ui.T
import org.luxmips.link.app.Ui.dp
import org.luxmips.link.remote.LuxLang

/**
 * Settings as the menu shows them: one line per setting, its value on the right in Lux; a tap
 * opens the options, each on its own line with what it does.
 */
class SettingsActivity : BaseActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val c = Ui.col(this).apply { setPadding(dp(24), dp(18), dp(24), dp(28)) }
        c.addView(Ui.title(this, getString(R.string.settings), Ui.SETTINGS), Ui.lp(bottom = dp(4)))

        c.addView(Ui.group(this, getString(R.string.s_cast)))
        c.addView(Ui.picker(this, getString(R.string.s_quality), listOf(
            Option(getString(R.string.s_q_smooth), "60", getString(R.string.s_q_smooth_sub)),
            Option(getString(R.string.s_q_saver), "30", getString(R.string.s_q_saver_sub))), Prefs.fps.toString()) { Prefs.fps = it.toInt() })
        val manual = slider(getString(R.string.s_bitrate_max), 2, 12, (Prefs.bitrateKbps / 1000).coerceIn(2, 12), { getString(R.string.mbps, it) }) { Prefs.bitrateKbps = it * 1000 }
        manual.visibility = if (Prefs.bitrateAuto) View.GONE else View.VISIBLE
        c.addView(Ui.picker(this, getString(R.string.s_bitrate), listOf(
            Option(getString(R.string.s_bitrate_auto), "auto", getString(R.string.s_bitrate_auto_sub)),
            Option(getString(R.string.s_bitrate_manual), "manual", getString(R.string.s_bitrate_manual_sub))), if (Prefs.bitrateAuto) "auto" else "manual") { v ->
            Prefs.bitrateAuto = v == "auto"; manual.visibility = if (v == "auto") View.GONE else View.VISIBLE
        })
        c.addView(manual)
        c.addView(Ui.picker(this, getString(R.string.s_audio), listOf(
            Option(getString(R.string.s_audio_on), "aac", getString(R.string.s_audio_on_sub)),
            Option(getString(R.string.s_audio_fast), "lpcm", getString(R.string.s_audio_fast_sub)),
            Option(getString(R.string.s_audio_off), "off", getString(R.string.s_audio_off_sub))), Prefs.audio,
            sub = if (Build.VERSION.SDK_INT < 29) getString(R.string.s_no_audio_old) else null) { Prefs.audio = it })
        toggle(c, R.string.s_mute_phone, Prefs.mutePhone) { Prefs.mutePhone = it }
        toggle(c, R.string.s_auto_confirm, Prefs.autoConfirm) { Prefs.autoConfirm = it }
        toggle(c, R.string.s_high, Prefs.highProfile) { Prefs.highProfile = it }

        c.addView(Ui.group(this, getString(R.string.s_remote)))
        c.addView(Ui.action(this, getString(R.string.ptr_title), getString(R.string.ptr_open_sub)) {
            startActivity(Intent(this, PointerSettingsActivity::class.java))
        })
        toggle(c, R.string.s_volume_keys, Prefs.volumeKeys) { Prefs.volumeKeys = it }

        c.addView(Ui.group(this, getString(R.string.s_app)))
        // the projector's 26 languages, each in its own name, English first
        c.addView(Ui.picker(this, getString(R.string.s_language),
            listOf(Option(getString(R.string.s_lang_system), "system")) + LuxLang.CODES.map { Option(LuxLang.nativeName(it), it) },
            currentLang()) { setLang(it) })
        toggle(c, R.string.s_haptics, Prefs.haptics) { Prefs.haptics = it }

        c.addView(Ui.group(this, getString(R.string.s_about)))
        c.addView(Ui.text(this, getString(R.string.about_text), T.SMALL, Ui.DIM), Ui.lp(top = dp(8)))
        c.addView(Ui.text(this, "LuxLink " + packageManager.getPackageInfo(packageName, 0).versionName, T.SMALL, Ui.MUTE), Ui.lp(top = dp(10)))
        val top = Ui.constrained(this, Ui.scroller(this, c))
        setContentView(top)
        Ui.edgeToEdge(this, top)
    }

    private fun toggle(c: LinearLayout, label: Int, on: Boolean, set: (Boolean) -> Unit) = c.addView(toggleRow(this, getString(label), null, on, set))

    private fun slider(label: String, min: Int, max: Int, value: Int, show: (Int) -> String, set: (Int) -> Unit) = Ui.col(this).apply {
        val r = Ui.row(context)
        r.addView(Ui.text(context, label, T.LIST, Ui.INK), Ui.lp(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        val v = Ui.text(context, show(value), T.LIST, Ui.LUX)
        r.addView(v)
        addView(r)
        addView(LevelView(context, min, max) { x -> v.text = show(x); set(x) }.apply { level = value })
        setPadding(0, dp(14), 0, dp(4))
    }

    private fun currentLang(): String {
        if (Build.VERSION.SDK_INT >= 33) {
            val locs = getSystemService(LocaleManager::class.java).applicationLocales
            if (!locs.isEmpty) return LuxLang.code(locs[0]) ?: "system"
            return "system"
        }
        return Prefs.lang
    }

    private fun setLang(l: String) {
        Prefs.lang = l
        if (Build.VERSION.SDK_INT >= 33) {
            getSystemService(LocaleManager::class.java).applicationLocales =
                if (l == "system") LocaleList.getEmptyLocaleList() else LocaleList.forLanguageTags(l)
        } else recreate()
    }
}

/** An on/off setting: its state in words on the right, Lux when on, Mute when off; a tap flips it. */
fun toggleRow(a: android.app.Activity, label: String, sub: String?, on: Boolean, set: (Boolean) -> Unit): LinearLayout {
    var v = on
    fun word() = a.getString(if (v) R.string.on else R.string.off)
    val row = Ui.action(a, label, sub, value = word(), chevron = false, valueColor = if (v) Ui.LUX else Ui.MUTE) {}
    row.setOnClickListener { Ui.tick(it); v = !v; set(v); Ui.setActionValue(row, word(), if (v) Ui.LUX else Ui.MUTE) }
    return row
}
