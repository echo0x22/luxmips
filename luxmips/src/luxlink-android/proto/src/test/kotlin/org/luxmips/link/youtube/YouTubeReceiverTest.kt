// SPDX-License-Identifier: GPL-2.0-only
// Tests of YouTube link routing and of YouTubeClient against a local stand-in for luxyoutube.
package org.luxmips.link.youtube

import java.net.InetAddress
import java.net.ServerSocket
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class YouTubeReceiverTest {
    @Test fun extractsUrlFromSharedText() {
        assertEquals(
            "https://youtu.be/aqz-KE-bpKQ?t=42",
            LinkRouter.extractUrl("Big Buck Bunny 60fps\nhttps://youtu.be/aqz-KE-bpKQ?t=42")
        )
        assertEquals(
            "https://en.wikipedia.org/wiki/Projector_(optics)",
            LinkRouter.extractUrl("See https://en.wikipedia.org/wiki/Projector_(optics).")
        )
        assertEquals(
            "https://example.com/a/b",
            LinkRouter.extractUrl("(check https://example.com/a/b), thanks!")
        )
        assertNull(LinkRouter.extractUrl("hello world, no link here"))
        assertNull(LinkRouter.extractUrl("javascript:alert(1)"))
        assertNull(LinkRouter.extractUrl("file:///etc/passwd"))
        assertNull(LinkRouter.extractUrl("https://user:pass@example.com/secret"))
    }

    @Test fun classifiesYouTubeVideoLinks() {
        assertEquals(YouTubeLink("aqz-KE-bpKQ", 90), LinkRouter.parseYouTube("https://www.youtube.com/watch?v=aqz-KE-bpKQ&t=1m30s"))
        assertEquals(YouTubeLink("dQw4w9WgXcQ", 42), LinkRouter.parseYouTube("https://youtu.be/dQw4w9WgXcQ?t=42"))
        assertEquals(YouTubeLink("abcdefghijk", 0), LinkRouter.parseYouTube("https://m.youtube.com/shorts/abcdefghijk?feature=share"))
        assertEquals(YouTubeLink("1234567890A", 3661), LinkRouter.parseYouTube("https://youtube.com/live/1234567890A?start=3661"))
        assertEquals(YouTubeLink("_-012345678", 3723), LinkRouter.parseYouTube("https://music.youtube.com/watch?list=PL1&v=_-012345678#t=1h2m3s"))
        // Non-video YouTube pages and other websites route to LuxSurf (null here)
        assertNull(LinkRouter.parseYouTube("https://www.youtube.com/@Blender"))
        assertNull(LinkRouter.parseYouTube("https://www.youtube.com/results?search_query=projector"))
        assertNull(LinkRouter.parseYouTube("https://en.wikipedia.org/wiki/Projector"))
        assertNull(LinkRouter.parseYouTube("https://notyoutube.com/watch?v=aqz-KE-bpKQ"))
    }

    @Test fun talksToLuxYouTubeHttpApi() {
        val ss = ServerSocket(0, 5, InetAddress.getLoopbackAddress())
        var lastPlayBody = ""
        val t = Thread {
            repeat(2) {
                val s = ss.accept()
                s.use {
                    val i = it.getInputStream()
                    val head = StringBuilder()
                    while (!head.endsWith("\r\n\r\n")) head.append(i.read().toChar())
                    val reqLine = head.lines().first()
                    val cl = head.lines().firstOrNull { l -> l.startsWith("Content-Length:", true) }
                        ?.substringAfter(':')?.trim()?.toIntOrNull() ?: 0
                    val body = if (cl > 0) String(i.readNBytes(cl), Charsets.UTF_8) else ""
                    val resp = when {
                        reqLine.startsWith("GET /luxyoutube/state") ->
                            """{"name":"VF320 LuxMIPS","lounge":"ready","code":"123 456 789 012","state":"idle","remotes":0,"video":"","title":"","author":"","quality":"0p0","error":"","version":"2026.11.28"}"""
                        reqLine.startsWith("POST /luxyoutube/play") -> {
                            lastPlayBody = body
                            """{"ok":true,"video":"aqz-KE-bpKQ","start":15}"""
                        }
                        else -> """{"ok":false}"""
                    }
                    val bytes = resp.toByteArray(Charsets.UTF_8)
                    it.getOutputStream().write(
                        ("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: ${bytes.size}\r\nConnection: close\r\n\r\n").toByteArray() + bytes
                    )
                }
            }
        }.apply { isDaemon = true; start() }

        val client = YouTubeClient("127.0.0.1", ss.localPort)
        val st = client.state()
        assertEquals("VF320 LuxMIPS", st.name)
        assertEquals("ready", st.lounge)
        assertEquals("123 456 789 012", st.code)

        val res = client.play("https://youtu.be/aqz-KE-bpKQ?t=15", "Big Buck Bunny")
        assertTrue(res.ok)
        assertEquals("aqz-KE-bpKQ", res.video)
        assertEquals(15, res.start)
        assertTrue(lastPlayBody.contains("url=https%3A%2F%2Fyoutu.be%2Faqz-KE-bpKQ%3Ft%3D15"))
        assertTrue(lastPlayBody.contains("title=Big+Buck+Bunny"))
        t.join(2000)
        ss.close()
    }

    @Test fun rejectsInvalidHttpUrls() {
        assertFalse(LinkRouter.isValidHttpUrl("ftp://example.com/a"))
        assertFalse(LinkRouter.isValidHttpUrl("https://example.com/a\nb"))
        assertFalse(LinkRouter.isValidHttpUrl("https://example.com/" + "x".repeat(2050)))
        assertNotNull(LinkRouter.extractUrl("http://192.168.1.10:8080/page"))
    }
}
