// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.remote

import java.util.Locale

/**
 * The projector's languages: the 26 codes LuxMenu offers (luxmips/tools/luxi18n.py langs), English
 * first, and the mapping from a phone's locale to them. The projector names its apps per language
 * with these codes (luxremote's "names" and "comments"), and the app's own language picker offers
 * the same list.
 */
object LuxLang {
    val CODES = listOf(
        "en", "ru", "uk", "de", "ja", "ko", "zh-CN", "zh-TW", "ar", "es", "fr", "it", "pt",
        "pl", "nl", "da", "nb", "sv", "fi", "ro", "tr", "el", "id", "ms", "vi", "th",
    )

    /** Each language in its own name (LuxMenu's "@name"), in the order of [CODES]. */
    val NATIVE = listOf(
        "English", "Русский", "Українська", "Deutsch", "日本語", "한국어", "简体中文", "繁體中文",
        "العربية", "Español", "Français", "Italiano", "Português", "Polski", "Nederlands", "Dansk",
        "Norsk", "Svenska", "Suomi", "Română", "Türkçe", "Ελληνικά", "Bahasa Indonesia",
        "Bahasa Melayu", "Tiếng Việt", "ไทย",
    )

    /**
     * The LuxMenu code for a locale's parts, or null when LuxMenu has no such language. Chinese goes
     * by script, then by region (Taiwan, Hong Kong and Macau write Traditional); Indonesian may come
     * as the legacy "in" (Android's Locale) or "id"; every Norwegian goes to Bokmål.
     */
    fun code(language: String, script: String = "", region: String = ""): String? {
        val l = language.lowercase(Locale.ROOT)
        return when (l) {
            "zh" -> when {
                script.equals("Hant", true) -> "zh-TW"
                script.equals("Hans", true) -> "zh-CN"
                region.uppercase(Locale.ROOT) in setOf("TW", "HK", "MO") -> "zh-TW"
                else -> "zh-CN"
            }
            "in", "id" -> "id"
            "nb", "no", "nn" -> "nb"
            else -> l.takeIf { it in CODES }
        }
    }

    fun code(locale: Locale): String? = code(locale.language, locale.script, locale.country)

    /** The code for a BCP 47 tag ("zh-Hant-HK", "pt-BR", "in"), or null. */
    fun codeForTag(tag: String): String? = if (tag.isBlank()) null else code(Locale.forLanguageTag(tag.replace('_', '-')))

    /** The language's own name for a code of [CODES], else the code itself. */
    fun nativeName(code: String): String = NATIVE.getOrNull(CODES.indexOf(code)) ?: code

    /**
     * A text the projector sent in several languages: the one for [code] when there is one, else the
     * Russian field older projectors send for "ru", else the English text.
     */
    fun pick(code: String?, texts: Map<String, String>, ru: String, en: String): String {
        if (code != null) {
            texts[code]?.takeIf { it.isNotBlank() }?.let { return it }
            if (code == "ru" && ru.isNotBlank()) return ru
        }
        return en
    }
}
