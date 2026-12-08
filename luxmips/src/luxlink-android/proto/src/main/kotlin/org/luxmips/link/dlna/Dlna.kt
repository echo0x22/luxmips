// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.dlna

import org.luxmips.link.discovery.Ssdp
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL

/**
 * A minimal UPnP AV control point for pushing a video link to a renderer (luxdlna: Apps > DLNA
 * video on the projector): the device description, the AVTransport control URL, then
 * SetAVTransportURI and Play over SOAP. luxdlna asks for OK on the projector before it fetches.
 */
class DlnaRenderer(val location: String, val name: String, private val controlUrl: String) {
    companion object {
        private const val AVT = "urn:schemas-upnp-org:service:AVTransport:1"

        /** Renderers on the network (SSDP), with their AVTransport endpoint. */
        fun find(timeoutMs: Int = 2000, host: String? = null): List<DlnaRenderer> =
            Ssdp.search(timeoutMs).filter { host == null || it.key == host }.mapNotNull { (_, loc) -> try { open(loc) } catch (e: Exception) { null } }

        fun open(location: String): DlnaRenderer {
            val xml = get(location)
            val name = Regex("<friendlyName>([^<]*)</friendlyName>").find(xml)?.groupValues?.get(1) ?: location
            val svc = Regex("<service>(.*?)</service>", RegexOption.DOT_MATCHES_ALL).findAll(xml).map { it.groupValues[1] }
                .firstOrNull { it.contains(AVT) } ?: throw IOException("no AVTransport service")
            val ctl = Regex("<controlURL>([^<]*)</controlURL>").find(svc)?.groupValues?.get(1) ?: throw IOException("no controlURL")
            return DlnaRenderer(location, unescape(name), URL(URL(location), ctl.trim()).toString())
        }

        private fun get(u: String): String {
            val c = URL(u).openConnection() as HttpURLConnection
            c.connectTimeout = 3000; c.readTimeout = 3000
            return c.inputStream.use { it.readBytes().toString(Charsets.UTF_8) }
        }

        fun escape(s: String) = s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;").replace("\"", "&quot;")
        private fun unescape(s: String) = s.replace("&lt;", "<").replace("&gt;", ">").replace("&quot;", "\"").replace("&amp;", "&")

        /** DIDL-Lite metadata with a title, so the projector can show what it plays. */
        fun didl(title: String, uri: String, mime: String = "video/mp4") =
            "<DIDL-Lite xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\" xmlns:dc=\"http://purl.org/dc/elements/1.1/\" " +
                "xmlns:upnp=\"urn:schemas-upnp-org:metadata-1-0/upnp/\"><item id=\"1\" parentID=\"0\" restricted=\"1\">" +
                "<dc:title>${escape(title)}</dc:title><upnp:class>object.item.videoItem</upnp:class>" +
                "<res protocolInfo=\"http-get:*:$mime:*\">${escape(uri)}</res></item></DIDL-Lite>"
    }

    /** One SOAP action; returns the response body (throws on a UPnP error). */
    fun action(name: String, args: List<Pair<String, String>>): String {
        val body = "<?xml version=\"1.0\" encoding=\"utf-8\"?><s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" " +
            "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body><u:$name xmlns:u=\"$AVT\">" +
            args.joinToString("") { (k, v) -> "<$k>${escape(v)}</$k>" } + "</u:$name></s:Body></s:Envelope>"
        val c = URL(controlUrl).openConnection() as HttpURLConnection
        c.requestMethod = "POST"
        c.doOutput = true
        c.connectTimeout = 3000; c.readTimeout = 8000
        c.setRequestProperty("Content-Type", "text/xml; charset=\"utf-8\"")
        c.setRequestProperty("SOAPACTION", "\"$AVT#$name\"")
        c.outputStream.use { it.write(body.toByteArray()) }
        val code = c.responseCode
        val text = (if (code < 400) c.inputStream else c.errorStream)?.use { it.readBytes().toString(Charsets.UTF_8) } ?: ""
        if (code != 200) throw IOException("$name: HTTP $code " + (Regex("<errorDescription>([^<]*)").find(text)?.groupValues?.get(1) ?: ""))
        return text
    }

    fun play(uri: String, title: String = uri.substringAfterLast('/')) {
        action("SetAVTransportURI", listOf("InstanceID" to "0", "CurrentURI" to uri, "CurrentURIMetaData" to didl(title, uri)))
        action("Play", listOf("InstanceID" to "0", "Speed" to "1"))
    }

    fun stop() { action("Stop", listOf("InstanceID" to "0")) }

    fun state(): String = Regex("<CurrentTransportState>([^<]*)").find(action("GetTransportInfo", listOf("InstanceID" to "0")))?.groupValues?.get(1) ?: ""
}

/**
 * A link to the projector's DLNA renderer in one call: open Apps > DLNA video through the paired
 * remote if no renderer answers, push the link, and confirm luxdlna's question with OK.
 */
object DlnaPush {
    fun push(host: String, uri: String, remote: org.luxmips.link.remote.LuxRemoteClient?, log: (String) -> Unit = {}): DlnaRenderer {
        var r = DlnaRenderer.find(1500, host).firstOrNull()
        if (r == null && remote != null && remote.isOpen) {
            log("opening DLNA video on the projector")
            remote.launch("dlna.app")
            val end = System.currentTimeMillis() + 12_000
            while (r == null && System.currentTimeMillis() < end) r = DlnaRenderer.find(1500, host).firstOrNull()
        }
        val rr = r ?: throw IOException("no DLNA renderer at $host (open Apps > DLNA video)")
        log("renderer ${rr.name}")
        rr.play(uri)
        if (remote != null && remote.isOpen) {
            // luxdlna asks before it fetches a new sender's link: press OK for it.
            for (i in 0 until 6) {
                Thread.sleep(700)
                val st = try { rr.state() } catch (e: IOException) { "" }
                log("state $st")
                if (st == "PLAYING") break
                remote.tap(org.luxmips.link.remote.Dev.REMOTE, org.luxmips.link.remote.Keys.OK)
            }
        }
        return rr
    }
}
