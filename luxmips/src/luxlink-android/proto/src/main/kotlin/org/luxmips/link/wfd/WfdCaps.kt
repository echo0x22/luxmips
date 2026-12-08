// SPDX-License-Identifier: GPL-2.0-only
package org.luxmips.link.wfd

/**
 * The sink's capabilities from its M3 reply (Wi-Fi Display R1, section 6.1) and our choice.
 * Video: CEA modes only (every sink must support CEA 640x480p60; VESA and handheld modes are
 * parsed but not chosen). Audio: LPCM and AAC at 48 kHz stereo.
 */
data class CeaMode(val index: Int, val width: Int, val height: Int, val fps: Int, val interlaced: Boolean = false)

object Cea {
    val MODES = listOf(
        CeaMode(0, 640, 480, 60), CeaMode(1, 720, 480, 60), CeaMode(2, 720, 480, 60, true),
        CeaMode(3, 720, 576, 50), CeaMode(4, 720, 576, 50, true), CeaMode(5, 1280, 720, 30),
        CeaMode(6, 1280, 720, 60), CeaMode(7, 1920, 1080, 30), CeaMode(8, 1920, 1080, 60),
        CeaMode(9, 1920, 1080, 60, true), CeaMode(10, 1280, 720, 25), CeaMode(11, 1280, 720, 50),
        CeaMode(12, 1920, 1080, 25), CeaMode(13, 1920, 1080, 50), CeaMode(14, 1920, 1080, 50, true),
        CeaMode(15, 1280, 720, 24), CeaMode(16, 1920, 1080, 24),
    )
    fun byIndex(i: Int) = MODES.firstOrNull { it.index == i }
}

data class H264Codec(val profiles: Int, val levels: Int, val cea: Long, val vesa: Long, val hh: Long) {
    fun supportsCea(i: Int) = (cea ushr i) and 1L == 1L
}

data class VideoFormats(val native: Int, val preferredModeSupported: Int, val codecs: List<H264Codec>) {
    /** The sink's native mode as a CEA index, if its native table is CEA. */
    val nativeCea: Int? get() = if (native and 7 == 0) native ushr 3 else null

    companion object {
        const val PROFILE_CBP = 0x01
        const val PROFILE_CHP = 0x02
        const val LEVEL_31 = 0x01
        const val LEVEL_32 = 0x02
        const val LEVEL_40 = 0x04
        const val LEVEL_41 = 0x08
        const val LEVEL_42 = 0x10

        fun parse(v: String): VideoFormats? {
            val t = v.trim()
            if (t.isEmpty() || t == "none") return null
            val parts = t.split(',').map { it.trim().split(Regex("\\s+")) }
            val first = parts[0]
            if (first.size < 2) return null
            val native = first[0].toIntOrNull(16) ?: return null
            val pref = first[1].toIntOrNull(16) ?: 0
            val codecs = ArrayList<H264Codec>()
            parts.forEachIndexed { i, p ->
                val f = if (i == 0) p.drop(2) else p
                if (f.size >= 5) {
                    val c = H264Codec(
                        f[0].toIntOrNull(16) ?: 0, f[1].toIntOrNull(16) ?: 0,
                        f[2].toLongOrNull(16) ?: 0, f[3].toLongOrNull(16) ?: 0, f[4].toLongOrNull(16) ?: 0,
                    )
                    codecs.add(c)
                }
            }
            return VideoFormats(native, pref, codecs)
        }
    }
}

data class AudioCodec(val name: String, val modes: Long, val latency: Int)

object AudioCodecs {
    fun parse(v: String): List<AudioCodec> {
        val t = v.trim()
        if (t.isEmpty() || t == "none") return emptyList()
        return t.split(',').mapNotNull {
            val f = it.trim().split(Regex("\\s+"))
            if (f.size < 2) null else AudioCodec(f[0].uppercase(), f[1].toLongOrNull(16) ?: 0, f.getOrNull(2)?.toIntOrNull(16) ?: 0)
        }
    }
}

enum class WfdAudio { NONE, AAC, LPCM }

/** What we stream, and the exact M4 lines that announce it. */
data class WfdChoice(
    val mode: CeaMode,
    val profile: Int,
    val level: Int,
    val audio: WfdAudio,
    val rtpPort: Int,
    val idrRequests: Boolean,
) {
    val videoLine get() = "00 00 %02x %02x %08x 00000000 00000000 00 0000 0000 00 none none".format(profile, level, 1L shl mode.index)
    val audioLine get() = when (audio) {
        WfdAudio.AAC -> "AAC 00000001 00"
        WfdAudio.LPCM -> "LPCM 00000002 00"
        WfdAudio.NONE -> null
    }
    val highProfile get() = profile == VideoFormats.PROFILE_CHP
}

data class WfdPrefs(
    /** Our wish; the chooser falls back along [modePreference]. */
    val width: Int = 1280,
    val height: Int = 720,
    val fps: Int = 60,
    val allowHigh: Boolean = true,
    val audio: WfdAudio = WfdAudio.AAC,
)

object WfdChooser {
    /** CEA modes in our order of preference: the wish first, then the nearest that a phone encodes well. */
    fun modePreference(p: WfdPrefs): List<Int> {
        val wish = Cea.MODES.firstOrNull { it.width == p.width && it.height == p.height && it.fps == p.fps && !it.interlaced }
        val order = listOf(6, 11, 5, 10, 15, 7, 13, 12, 16, 8, 1, 3, 0)
        return (listOfNotNull(wish?.index) + order).distinct()
    }

    fun levelFor(m: CeaMode): Int {
        val mbps = (m.width / 16) * ((m.height + 15) / 16) * m.fps
        return when {
            mbps <= 108000 -> VideoFormats.LEVEL_31
            mbps <= 216000 -> VideoFormats.LEVEL_32
            mbps <= 245760 -> VideoFormats.LEVEL_40
            else -> VideoFormats.LEVEL_42
        }
    }

    fun choose(m3: Map<String, String>, p: WfdPrefs): WfdChoice {
        val vf = m3["wfd_video_formats"]?.let { VideoFormats.parse(it) }
        val codecs = vf?.codecs.orEmpty()
        var mode = Cea.byIndex(0)!!
        var codec: H264Codec? = null
        loop@ for (i in modePreference(p)) {
            for (c in codecs.sortedByDescending { if (p.allowHigh && it.profiles and VideoFormats.PROFILE_CHP != 0) 1 else 0 }) {
                if (c.supportsCea(i)) { mode = Cea.byIndex(i)!!; codec = c; break@loop }
            }
        }
        val profile = if (p.allowHigh && codec != null && codec.profiles and VideoFormats.PROFILE_CHP != 0)
            VideoFormats.PROFILE_CHP else VideoFormats.PROFILE_CBP
        // The lowest level that carries the mode, but never above what the sink said.
        val need = levelFor(mode)
        val sinkMax = codec?.levels?.takeIf { it != 0 }?.let { Integer.highestOneBit(it) } ?: VideoFormats.LEVEL_31
        val level = minOf(need, sinkMax)
        val ac = m3["wfd_audio_codecs"]?.let { AudioCodecs.parse(it) }.orEmpty()
        val aac = ac.any { it.name == "AAC" && it.modes and 1L != 0L }
        val lpcm = ac.any { it.name == "LPCM" && it.modes and 2L != 0L }
        val audio = when (p.audio) {
            WfdAudio.NONE -> WfdAudio.NONE
            WfdAudio.LPCM -> if (lpcm) WfdAudio.LPCM else if (aac) WfdAudio.AAC else WfdAudio.NONE
            WfdAudio.AAC -> if (aac) WfdAudio.AAC else if (lpcm) WfdAudio.LPCM else WfdAudio.NONE
        }
        val port = m3["wfd_client_rtp_ports"]?.let { Regex("unicast\\s+(\\d+)").find(it)?.groupValues?.get(1)?.toIntOrNull() } ?: 1028
        val idr = m3["wfd_idr_request_capability"]?.trim() == "1"
        return WfdChoice(mode, profile, level, audio, port, idr)
    }
}
