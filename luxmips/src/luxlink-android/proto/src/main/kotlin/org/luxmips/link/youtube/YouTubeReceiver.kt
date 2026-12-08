// SPDX-License-Identifier: GPL-2.0-only
// The projector's luxyoutube receiver: routing shared YouTube links (LinkRouter) and its HTTP API
// (YouTubeClient).
package org.luxmips.link.youtube

import org.luxmips.link.util.Json
import org.luxmips.link.util.int
import org.luxmips.link.util.str
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URI
import java.net.URL
import java.net.URLEncoder

/** A parsed YouTube video link (11-character video id and optional start offset in seconds). */
data class YouTubeLink(val videoId: String, val startSeconds: Int = 0)

/** Snapshot returned by GET /luxyoutube/state on the projector. */
data class ReceiverState(
    val name: String,
    val lounge: String,
    val code: String,
    val state: String,
    val remotes: Int,
    val video: String,
    val title: String,
    val author: String,
    val quality: String,
    val error: String,
    val version: String,
)

/** Result of POST /luxyoutube/play. */
data class PlayResult(val ok: Boolean, val video: String = "", val start: Int = 0, val error: String = "")

/**
 * URL extraction and YouTube link classification for "Share -> LuxLink".
 * Any http(s) URL carrying a YouTube video id goes to the projector's luxyoutube receiver (:8321);
 * every other http(s) URL goes through luxremote's authenticated "open" command to LuxSurf.
 */
object LinkRouter {
    private val URL_RE = Regex("""https?://[^\s<>"'\u0000-\u0020\u007f]+""", RegexOption.IGNORE_CASE)
    private val ID_RE = Regex("""[A-Za-z0-9_-]{11}""")
    private val YT_HOSTS = setOf(
        "youtube.com", "www.youtube.com", "m.youtube.com", "music.youtube.com",
        "youtube-nocookie.com", "www.youtube-nocookie.com",
    )
    private val SHORT_HOSTS = setOf("youtu.be", "www.youtu.be")

    /** Find the first http(s) URL inside shared text, stripping trailing sentence punctuation. */
    fun extractUrl(text: String?): String? {
        if (text.isNullOrBlank()) return null
        val raw = URL_RE.find(text)?.value ?: return null
        var s = raw
        while (s.isNotEmpty()) {
            val last = s.last()
            val strip = when (last) {
                '.', ',', ';', ':', '!', '?', '>', ']', '}', '"', '\'' -> true
                ')' -> s.count { it == ')' } > s.count { it == '(' }
                else -> false
            }
            if (!strip) break
            s = s.dropLast(1)
        }
        return if (isValidHttpUrl(s)) s else null
    }

    /** Strict http/https check matching luxremote's server-side validation. */
    fun isValidHttpUrl(url: String): Boolean {
        if (url.length < 10 || url.length > 2048) return false
        if (!(url.startsWith("http://", true) || url.startsWith("https://", true))) return false
        if (url.any { it.code <= 0x20 || it.code >= 0x7f }) return false
        return try {
            val u = URI(url)
            val h = u.host
            !h.isNullOrBlank() && u.userInfo == null
        } catch (_: Exception) {
            false
        }
    }

    /** Parse a YouTube video URL; returns null for non-YouTube URLs or non-video YouTube pages. */
    fun parseYouTube(url: String): YouTubeLink? {
        val u = try { URI(url.trim()) } catch (_: Exception) { return null }
        val scheme = u.scheme?.lowercase() ?: return null
        if (scheme != "http" && scheme != "https") return null
        val host = u.host?.lowercase() ?: return null
        val path = u.rawPath ?: ""
        val id = when {
            host in SHORT_HOSTS -> path.trimStart('/').substringBefore('/')
            host in YT_HOSTS -> when {
                path == "/watch" || path == "/watch/" -> queryParam(u.rawQuery, "v")
                path.startsWith("/shorts/") -> path.removePrefix("/shorts/").substringBefore('/')
                path.startsWith("/live/") -> path.removePrefix("/live/").substringBefore('/')
                path.startsWith("/embed/") -> path.removePrefix("/embed/").substringBefore('/')
                path.startsWith("/v/") -> path.removePrefix("/v/").substringBefore('/')
                else -> null
            }
            else -> null
        } ?: return null
        if (!ID_RE.matches(id)) return null
        val tRaw = queryParam(u.rawQuery, "t")
            ?: queryParam(u.rawQuery, "start")
            ?: queryParam(u.rawFragment, "t")
        val start = parseTime(tRaw)
        return YouTubeLink(id, start)
    }

    private fun queryParam(query: String?, name: String): String? {
        if (query.isNullOrEmpty()) return null
        for (part in query.split('&')) {
            val eq = part.indexOf('=')
            if (eq > 0 && part.substring(0, eq) == name) return part.substring(eq + 1)
        }
        return null
    }

    internal fun parseTime(raw: String?): Int {
        if (raw.isNullOrEmpty()) return 0
        var total = 0
        var n = 0
        var any = false
        for (ch in raw) {
            when {
                ch in '0'..'9' -> { n = n * 10 + (ch - '0'); any = true }
                ch == 'h' || ch == 'H' -> { total += n * 3600; n = 0 }
                ch == 'm' || ch == 'M' -> { total += n * 60; n = 0 }
                ch == 's' || ch == 'S' -> { total += n; n = 0 }
                else -> break
            }
        }
        return if (any) (total + n).coerceAtLeast(0) else 0
    }
}

/** HTTP client for the projector's luxyoutube receiver daemon (default port 8321). */
class YouTubeClient(val host: String, val port: Int = DEFAULT_PORT) {
    companion object {
        const val DEFAULT_PORT = 8321
    }

    private fun baseUrl(): String {
        val h = if (host.contains(':') && !host.startsWith("[")) "[$host]" else host
        return "http://$h:$port"
    }

    fun play(url: String, title: String? = null, timeoutMs: Int = 6000): PlayResult {
        val form = buildString {
            append("url=").append(URLEncoder.encode(url, "UTF-8"))
            if (!title.isNullOrBlank()) append("&title=").append(URLEncoder.encode(title.take(180), "UTF-8"))
        }
        val (code, body) = request("POST", "/luxyoutube/play", form, timeoutMs)
        val m = try { Json.obj(body) } catch (_: Exception) { emptyMap() }
        val ok = code == 200 && m["ok"] == true
        return PlayResult(ok, m.str("video"), m.int("start"), m.str("error").ifEmpty { if (ok) "" else "HTTP $code" })
    }

    fun state(timeoutMs: Int = 4000): ReceiverState {
        val (code, body) = request("GET", "/luxyoutube/state", null, timeoutMs)
        if (code != 200) throw IOException("HTTP $code")
        val m = Json.obj(body)
        return ReceiverState(
            name = m.str("name"),
            lounge = m.str("lounge"),
            code = m.str("code"),
            state = m.str("state"),
            remotes = m.int("remotes"),
            video = m.str("video"),
            title = m.str("title"),
            author = m.str("author"),
            quality = m.str("quality"),
            error = m.str("error"),
            version = m.str("version"),
        )
    }

    fun cmd(command: String, t: Double? = null, timeoutMs: Int = 4000): Boolean {
        val form = buildString {
            append("c=").append(URLEncoder.encode(command, "UTF-8"))
            if (t != null) append("&t=").append(t)
        }
        val (code, _) = request("POST", "/luxyoutube/cmd", form, timeoutMs)
        return code == 200
    }

    private fun request(method: String, path: String, form: String?, timeoutMs: Int): Pair<Int, String> {
        val c = (URL(baseUrl() + path).openConnection() as HttpURLConnection).apply {
            requestMethod = method
            connectTimeout = timeoutMs
            readTimeout = timeoutMs
            useCaches = false
            if (form != null) {
                doOutput = true
                setRequestProperty("Content-Type", "application/x-www-form-urlencoded")
            }
        }
        return try {
            if (form != null) c.outputStream.use { it.write(form.toByteArray(Charsets.UTF_8)) }
            val code = c.responseCode
            val stream = if (code in 200..399) c.inputStream else c.errorStream
            val body = stream?.use { it.readBytes().toString(Charsets.UTF_8) } ?: ""
            code to body
        } finally {
            c.disconnect()
        }
    }
}
