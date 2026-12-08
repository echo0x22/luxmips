// SPDX-License-Identifier: GPL-2.0-only
// The phone's locale -> the projector's language codes, and per-language app names.
package org.luxmips.link.remote

import org.luxmips.link.util.Json
import java.util.Locale
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNull

class LuxLangTest {
    @Test fun everyLanguageOnce() {
        assertEquals(26, LuxLang.CODES.size)
        assertEquals(26, LuxLang.CODES.toSet().size)
        assertEquals(LuxLang.CODES.size, LuxLang.NATIVE.size)
        assertEquals("en", LuxLang.CODES.first())
        for (c in LuxLang.CODES) assertEquals(c, LuxLang.codeForTag(c), c)
    }

    @Test fun plainLanguages() {
        assertEquals("en", LuxLang.code("en", "", "US"))
        assertEquals("ru", LuxLang.code("ru"))
        assertEquals("pt", LuxLang.codeForTag("pt-BR"))
        assertEquals("pt", LuxLang.codeForTag("pt-PT"))
        assertEquals("ar", LuxLang.codeForTag("ar-EG"))
        assertEquals("th", LuxLang.code(Locale.forLanguageTag("th-TH")))
        assertEquals("de", LuxLang.code(Locale.GERMANY))
        assertNull(LuxLang.code("he"))
        assertNull(LuxLang.codeForTag("fil-PH"))
        assertNull(LuxLang.codeForTag(""))
    }

    @Test fun chinese() {
        assertEquals("zh-CN", LuxLang.codeForTag("zh-Hans"))
        assertEquals("zh-CN", LuxLang.codeForTag("zh-CN"))
        assertEquals("zh-CN", LuxLang.codeForTag("zh-Hans-HK"))     // the script wins over the region
        assertEquals("zh-CN", LuxLang.codeForTag("zh-SG"))
        assertEquals("zh-CN", LuxLang.codeForTag("zh"))
        assertEquals("zh-TW", LuxLang.codeForTag("zh-Hant"))
        assertEquals("zh-TW", LuxLang.codeForTag("zh-TW"))
        assertEquals("zh-TW", LuxLang.codeForTag("zh-HK"))
        assertEquals("zh-TW", LuxLang.codeForTag("zh-MO"))
        assertEquals("zh-TW", LuxLang.codeForTag("zh-Hant-CN"))
        assertEquals("zh-TW", LuxLang.code(Locale.TRADITIONAL_CHINESE))
        assertEquals("zh-CN", LuxLang.code(Locale.SIMPLIFIED_CHINESE))
        assertEquals("zh-TW", LuxLang.codeForTag("zh_TW"))
    }

    @Test fun legacyAndNorwegian() {
        assertEquals("id", LuxLang.code("in", "", "ID"))             // Android's Locale says "in"
        assertEquals("id", LuxLang.code("id"))
        assertEquals("id", LuxLang.codeForTag("in-ID"))
        assertEquals("id", LuxLang.code(Locale("in", "ID")))
        assertEquals("nb", LuxLang.codeForTag("nb-NO"))
        assertEquals("nb", LuxLang.codeForTag("no"))
        assertEquals("nb", LuxLang.codeForTag("nn"))
        assertEquals("ms", LuxLang.codeForTag("ms-MY"))
    }

    @Test fun nativeNames() {
        assertEquals("English", LuxLang.nativeName("en"))
        assertEquals("Русский", LuxLang.nativeName("ru"))
        assertEquals("العربية", LuxLang.nativeName("ar"))
        assertEquals("xx", LuxLang.nativeName("xx"))
    }

    @Test fun pickFallsBack() {
        val names = mapOf("de" to "Schach", "ru" to "Шахматы", "ja" to " ")
        assertEquals("Schach", LuxLang.pick("de", names, "", "Chess"))
        assertEquals("Chess", LuxLang.pick("fr", names, "", "Chess"))
        assertEquals("Chess", LuxLang.pick("ja", names, "", "Chess"))      // blank counts as missing
        assertEquals("Chess", LuxLang.pick(null, names, "Шахматы", "Chess"))
        assertEquals("Шахматы", LuxLang.pick("ru", emptyMap(), "Шахматы", "Chess"))  // an older projector
        assertEquals("Шахматы", LuxLang.pick("ru", names, "", "Chess"))
        assertEquals("Chess", LuxLang.pick("en", names, "Шахматы", "Chess"))
    }

    @Test fun appEntryWithLanguages() {
        @Suppress("UNCHECKED_CAST")
        val m = Json.obj("""{"f":"chess.app","name":"Chess","name_ru":"Шахматы","comment":"Play chess","comment_ru":"Шахматы с компьютером",
            "names":{"en":"Chess","de":"Schach","zh-CN":"国际象棋","ar":"شطرنج","th":7},"comments":{"de":"Schach gegen den Computer"},
            "cat":"Games","icon":"chess","ok":1,"remote":0}""")
        val a = RemoteApp.from(m)
        assertEquals("chess.app", a.id)
        assertEquals("Games", a.category)
        assertEquals("Schach", a.nameFor("de"))
        assertEquals("国际象棋", a.nameFor("zh-CN"))
        assertEquals("شطرنج", a.nameFor("ar"))
        assertEquals("Chess", a.nameFor("th"))                         // not a string: ignored
        assertEquals("Шахматы", a.nameFor("ru"))
        assertEquals("Chess", a.nameFor(null))
        assertEquals("Schach gegen den Computer", a.commentFor("de"))
        assertEquals("Play chess", a.commentFor("fr"))
        assertEquals("Шахматы с компьютером", a.commentFor("ru"))
        assertEquals(true, a.ok)
        assertEquals(false, a.remote)
    }

    @Test fun appEntryFromAnOlderProjector() {
        val a = RemoteApp.from(Json.obj("""{"f":"doom2.app","name":"DOOM II","name_ru":"","comment":"","comment_ru":"","cat":"Games","icon":"flame","ok":1,"remote":1}"""))
        assertEquals(emptyMap(), a.names)
        assertEquals("DOOM II", a.nameFor("ru"))
        assertEquals("DOOM II", a.nameFor("ja"))
        assertEquals("", a.commentFor("de"))
    }
}
