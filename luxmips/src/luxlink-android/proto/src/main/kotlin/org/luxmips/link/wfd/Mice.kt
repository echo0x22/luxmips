// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.wfd

import java.io.Closeable
import java.io.IOException
import java.net.InetSocketAddress
import java.net.Socket

/**
 * MS-MICE ([MS-MICE] 2.2): Miracast over an infrastructure network. The source opens TCP 7250 on
 * the sink and sends SOURCE_READY (its friendly name, its RTSP port, a source id); the sink asks
 * its user, then connects to that RTSP port. STOP_PROJECTION ends it from our side.
 * Message: u16 size (whole message), u8 version 1, u8 command, then TLVs (u8 type, u16 length, value).
 */
class MiceClient private constructor(private val socket: Socket) : Closeable {
    companion object {
        const val PORT = 7250
        const val CMD_SOURCE_READY = 1
        const val CMD_STOP_PROJECTION = 2
        const val TLV_FRIENDLY_NAME = 0
        const val TLV_RTSP_PORT = 2
        const val TLV_SOURCE_ID = 3
        /**
         * LuxLink extension (not in [MS-MICE]; luxmiracast and other sinks skip unknown TLVs): the
         * source's own IPv4 address in ASCII. Some access points rewrite client-to-client source
         * addresses (the sink then sees the gateway and its connect-back fails); a sink that knows
         * this TLV can connect to the address given here instead.
         */
        const val TLV_LUX_SOURCE_IPV4 = 0x80

        fun sourceReady(name: String, rtspPort: Int, sourceId: ByteArray, sourceIp: String? = null): ByteArray {
            require(sourceId.size == 16)
            val fn = name.take(60).toByteArray(Charsets.UTF_16LE)
            val body = java.io.ByteArrayOutputStream()
            fun tlv(t: Int, v: ByteArray) { body.write(t); body.write(v.size ushr 8); body.write(v.size and 255); body.write(v) }
            tlv(TLV_FRIENDLY_NAME, fn)
            tlv(TLV_RTSP_PORT, byteArrayOf((rtspPort ushr 8).toByte(), rtspPort.toByte()))
            tlv(TLV_SOURCE_ID, sourceId)
            if (sourceIp != null) tlv(TLV_LUX_SOURCE_IPV4, sourceIp.toByteArray(Charsets.US_ASCII))
            return message(CMD_SOURCE_READY, body.toByteArray())
        }

        fun stopProjection(): ByteArray = message(CMD_STOP_PROJECTION, ByteArray(0))

        private fun message(cmd: Int, tlvs: ByteArray): ByteArray {
            val n = 4 + tlvs.size
            return byteArrayOf((n ushr 8).toByte(), n.toByte(), 1, cmd.toByte()) + tlvs
        }

        /** Connect to the sink and announce us. The socket stays open for the session. */
        fun announce(host: String, name: String, rtspPort: Int, sourceId: ByteArray, timeoutMs: Int = 5000, port: Int = PORT,
                     tellAddress: Boolean = false): MiceClient {
            val s = Socket()
            try {
                s.connect(InetSocketAddress(host, port), timeoutMs)
                s.tcpNoDelay = true
                val mine = (s.localAddress as? java.net.Inet4Address)?.hostAddress?.takeIf { tellAddress }
                s.getOutputStream().write(sourceReady(name, rtspPort, sourceId, mine))
            } catch (e: IOException) {
                s.close()
                throw e
            }
            return MiceClient(s)
        }
    }

    val sinkAddress get() = socket.inetAddress

    fun stop() {
        try { socket.getOutputStream().write(stopProjection()) } catch (_: IOException) { }
        close()
    }

    override fun close() { try { socket.close() } catch (_: IOException) { } }
}
