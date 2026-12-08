// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.app

import android.app.Activity
import android.content.Context
import android.content.res.Configuration
import android.os.Build
import org.luxmips.link.remote.LuxLang
import java.util.Locale

/**
 * The app's language. Follows the phone's system language by default (English, res/values/, for a
 * language the projector does not offer). Before Android 13 there is no per-app LocaleManager, so
 * a language chosen in Settings (a LuxMenu code, LuxLang) wraps the context here; from 13 on
 * LocaleManager handles the choice for the whole app.
 */
open class BaseActivity : Activity() {
    override fun attachBaseContext(base: Context) {
        val p = base.getSharedPreferences("luxlink", Context.MODE_PRIVATE)
        val lang = p.getString("lang", "system")!!
        if (lang == "system" || Build.VERSION.SDK_INT >= 33) return super.attachBaseContext(base)
        if (LuxLang.code(base.resources.configuration.locales[0]) == lang) return super.attachBaseContext(base)
        val conf = Configuration(base.resources.configuration)
        conf.setLocale(Locale.forLanguageTag(lang))
        super.attachBaseContext(base.createConfigurationContext(conf))
    }
}
