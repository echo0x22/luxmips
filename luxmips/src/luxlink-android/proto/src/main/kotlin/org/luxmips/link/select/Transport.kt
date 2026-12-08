// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.select

/** The ways we can put the phone's screen on a projector. */
enum class Transport(val id: String) {
    /** Miracast over the shared network: MS-MICE start, RTSP, RTP/MPEG-TS over UDP. The 60 fps path. */
    MIRACAST_LAN("miracast-lan"),
    /** Miracast over a Wi-Fi Direct group (no shared network). */
    MIRACAST_P2P("miracast-p2p"),
    /** HiChip's own protocol to a stock HiChip box on the network (TCP 8980/8981/8982). */
    HCLINK_LAN("hclink-lan"),
    /** HiChip's protocol over Wi-Fi Direct, as its QR code asks (the phone is group owner). */
    HCLINK_P2P("hclink-p2p");

    companion object { fun of(id: String?) = values().firstOrNull { it.id == id } }
}

/** Everything discovery learnt about one projector (merged by address or name). */
data class Device(
    val key: String,
    val name: String,
    /** IPv4 address on the shared network, if any. */
    val host: String? = null,
    val mdnsHost: String? = null,
    /** A LuxMIPS projector (its remote answered /whoami, or its name says so). */
    val luxmips: Boolean = false,
    val remotePort: Int? = null,
    /** Its Miracast sink answers on the LAN now (_display._tcp; luxmiracast's app is open). */
    val miracastLan: Boolean = false,
    val miracastPort: Int = 7250,
    /** Wi-Fi Direct device address (mDNS p2pMAC, a Wi-Fi Direct peer with WFD sink info, a QR code). */
    val p2pMac: String? = null,
    /** It is a Wi-Fi Display sink seen in a Wi-Fi Direct scan right now. */
    val p2pSink: Boolean = false,
    /** A stock HiChip receiver announcing on 8989. */
    val hclink: Boolean = false,
    /** HiChip QR code that asks for Wi-Fi Direct (with the receiver's name for the peer finder). */
    val hclinkP2pName: String? = null,
    /** luxcastd answered (encrypted LuxCast receiver; informational). */
    val luxcast: Boolean = false,
    /** UPnP AVTransport renderer description (luxdlna). */
    val dlnaLocation: String? = null,
    val lastSeenMs: Long = System.currentTimeMillis(),
) {
    fun merge(o: Device) = copy(
        name = if (o.name.isNotBlank() && (name.isBlank() || name == host)) o.name else name,
        host = o.host ?: host, mdnsHost = o.mdnsHost ?: mdnsHost, luxmips = luxmips || o.luxmips,
        remotePort = o.remotePort ?: remotePort, miracastLan = miracastLan || o.miracastLan,
        miracastPort = if (o.miracastLan) o.miracastPort else miracastPort,
        p2pMac = o.p2pMac ?: p2pMac, p2pSink = p2pSink || o.p2pSink, hclink = hclink || o.hclink,
        hclinkP2pName = o.hclinkP2pName ?: hclinkP2pName, luxcast = luxcast || o.luxcast,
        dlnaLocation = o.dlnaLocation ?: dlnaLocation, lastSeenMs = maxOf(lastSeenMs, o.lastSeenMs),
    )
}

/** What the phone can do right now. */
data class Situation(
    /** On Wi-Fi (or Ethernet) with an IPv4 address: a LAN path is possible. */
    val onLan: Boolean,
    val wifiDirect: Boolean,
    /** Android 10+: playback audio can be captured. */
    val audioCapture: Boolean,
    /** We hold a pairing token for this projector's remote (it can open Miracast and press OK for us). */
    val remotePaired: Boolean = false,
)

data class Choice(val transport: Transport, val available: Boolean, val reason: String, val needs: String? = null)

/**
 * Picks the best transport for a device in the current situation. The first entry of [rank] is the
 * choice; the user may override it (kept per device), as long as the override is still possible.
 *
 *  1. A LuxMIPS projector on the same network: Miracast over the LAN. Measured 720p60, 60.0 fps,
 *     ~17 ms in the projector, 0 lost; UDP, so a lost packet costs one frame until the next key frame
 *     instead of stalling a TCP stream. Its Miracast app must be open: a paired remote opens it and
 *     confirms the request for us; otherwise the user presses OK on the projector.
 *  2. A stock HiChip box on the network: HCLink (the only protocol it speaks besides its own
 *     Miracast, which needs Wi-Fi Direct).
 *  3. No shared network, a Wi-Fi Display sink nearby: Miracast over Wi-Fi Direct.
 *  4. A HiChip QR code asking for Wi-Fi Direct: HCLink over Wi-Fi Direct.
 */
object TransportSelector {
    fun rank(d: Device, s: Situation, override: Transport? = null): List<Choice> {
        val lan = s.onLan && d.host != null
        val list = ArrayList<Choice>()
        if (d.luxmips || d.miracastLan) {
            val ready = d.miracastLan || s.remotePaired
            list.add(Choice(Transport.MIRACAST_LAN, lan,
                if (lan) "Same network: Miracast over Wi-Fi, 60 fps, lowest latency" else "Not on the same network",
                needs = if (lan && !ready) "Open Apps > Miracast on the projector (or pair the remote to open it from here)" else null))
        }
        if (d.hclink) list.add(Choice(Transport.HCLINK_LAN, lan,
            if (lan) "HiChip receiver on the network: its own protocol" else "Not on the same network"))
        // A HiChip QR code names its own Wi-Fi Direct mode: that one first for that receiver.
        if (d.hclinkP2pName != null) list.add(Choice(Transport.HCLINK_P2P, s.wifiDirect,
            if (s.wifiDirect) "HiChip Wi-Fi Direct (from its QR code)" else "This phone has no Wi-Fi Direct"))
        if (d.p2pMac != null || d.p2pSink) list.add(Choice(Transport.MIRACAST_P2P, s.wifiDirect,
            if (s.wifiDirect) "Wi-Fi Direct: direct link (works without a shared network)" else "This phone has no Wi-Fi Direct",
            needs = if (d.luxmips && !d.p2pSink) "Turn on Wi-Fi Direct in the projector's Miracast app" else null))
        // Order: available first, LAN before P2P (P2P stays selectable as override or offline fallback).
        val ordered = list.sortedBy { if (it.available) 0 else 1 }
        val o = override?.let { t -> ordered.firstOrNull { it.transport == t && it.available } }
        return if (o != null) listOf(o.copy(reason = "Your choice: " + o.reason)) + ordered.filter { it !== o } else ordered
    }

    fun best(d: Device, s: Situation, override: Transport? = null): Choice? = rank(d, s, override).firstOrNull { it.available }
}

/** Video settings per transport and link (the encoder is configured from this). */
data class StreamPlan(val width: Int, val height: Int, val fps: Int, val bitrate: Int, val keyIntervalS: Float) {
    companion object {
        /** Miracast to the VF320: the panel is 1280x720 and the measured 60 fps path is 8 Mbit/s. */
        fun miracast(width: Int = 1280, height: Int = 720, fps: Int = 60, bitrate: Int = 8_000_000) =
            StreamPlan(width, height, fps, bitrate, 2f)
    }
}
