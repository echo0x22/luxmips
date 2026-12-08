// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.remote

/**
 * "Live" typing (the page's syncLive): the text field is compared with what was already typed, and
 * the difference becomes key presses. Deletions are backspaces; an edit in the middle is
 * ← (to the edit) … ⌫ … text … → (back to the end), which shells and text fields follow; the
 * keyboard's autocorrect therefore works too. Characters outside the US layout (Cyrillic) are not
 * typed; they are reported in [untyped].
 */
class LiveTyper(private val out: Output) {
    interface Output {
        fun tap(code: Int)          // a keyboard key (← →)
        fun text(s: String)         // typed by the server ("\b" = backspace)
    }

    private var prev: List<String> = emptyList()      // code points as strings
    private var typedMask: List<Boolean> = emptyList()
    var untyped = StringBuilder(); private set

    private fun typable(c: String): Boolean = c == "\n" || c == "\t" || (c.length == 1 && c[0] in ' '..'~')

    private fun cps(s: String): List<String> {
        val out = ArrayList<String>(s.length)
        var i = 0
        while (i < s.length) { val n = Character.charCount(s.codePointAt(i)); out.add(s.substring(i, i + n)); i += n }
        return out
    }

    fun reset() { prev = emptyList(); typedMask = emptyList(); untyped = StringBuilder() }

    /** The field now reads [now]. */
    fun sync(now: String) {
        val cur = cps(now)
        var p = 0
        while (p < prev.size && p < cur.size && prev[p] == cur[p]) p++
        var s = 0
        while (s < prev.size - p && s < cur.size - p && prev[prev.size - 1 - s] == cur[cur.size - 1 - s]) s++
        val tail = typedMask.subList(prev.size - s, typedMask.size).count { it }
        val del = typedMask.subList(p, prev.size - s).count { it }
        val ins = cur.subList(p, cur.size - s)
        val sb = StringBuilder()
        repeat(tail) { out.tap(Keys.K_LEFT) }
        repeat(del) { sb.append('\b') }
        for (c in ins) if (typable(c)) sb.append(c) else untyped.append(c)
        if (sb.isNotEmpty()) out.text(sb.toString())
        repeat(tail) { out.tap(Keys.K_RIGHT) }
        typedMask = typedMask.subList(0, p) + ins.map { typable(it) } + typedMask.subList(prev.size - s, typedMask.size)
        prev = cur
    }
}
