// SPDX-License-Identifier: GPL-2.0-only
// LuxLink's laptop tools: the app's protocol code from the command line, for tests against the real
// projector (Miracast, the one-tap flow, DLNA, the remote, discovery, TS files, HiChip sending).
package org.luxmips.link.tools

import org.luxmips.link.air.AirMouse
import org.luxmips.link.air.Q
import org.luxmips.link.discovery.HcListener
import org.luxmips.link.discovery.Lxc2Probe
import org.luxmips.link.discovery.Mdns
import org.luxmips.link.discovery.RemoteProbe
import org.luxmips.link.discovery.Ssdp
import org.luxmips.link.hclink.HcLinkSender
import org.luxmips.link.hclink.HcSetv
import org.luxmips.link.remote.Dev
import org.luxmips.link.remote.Keys
import org.luxmips.link.remote.LuxRemoteClient
import org.luxmips.link.remote.PairInfo
import org.luxmips.link.remote.PairingUrl
import org.luxmips.link.remote.RemoteApp
import org.luxmips.link.remote.RemoteState
import org.luxmips.link.ts.Adts
import org.luxmips.link.ts.H264
import org.luxmips.link.util.Log
import org.luxmips.link.util.nowUs
import org.luxmips.link.wfd.MiracastSender
import org.luxmips.link.wfd.WfdAudio
import org.luxmips.link.wfd.WfdChoice
import org.luxmips.link.wfd.WfdPrefs
import java.io.File
import java.net.InetAddress
import java.util.concurrent.CountDownLatch
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import kotlin.math.PI
import kotlin.math.sin
import kotlin.system.exitProcess

private fun usage(): Nothing {
    System.err.println("""
        luxlink-tool mira (--mice IP | --listen) --h264 FILE [--aac FILE | --lpcm-hz N | --no-audio] [--fps 60] [--duration S] [--name N] [--baseline]
        luxlink-tool remote URL [--keys] [--laser] [--vol]     (URL = the pairing link from /run/luxremote.url)
        luxlink-tool discover [HOST...]
        luxlink-tool hcsend HOST --h264 FILE [--duration S]     (HCLink sender against a receiver)
    """.trimIndent())
    exitProcess(2)
}

fun main(args: Array<String>) {
    if (args.isEmpty()) usage()
    val a = args.drop(1)
    fun opt(n: String) = a.indexOf(n).takeIf { it >= 0 }?.let { a.getOrNull(it + 1) }
    fun flag(n: String) = a.contains(n)
    Log.verbose = flag("-v")
    when (args[0]) {
        "mira" -> mira(opt("--mice") ?: if (flag("--listen")) null else usage(), File(opt("--h264") ?: usage()), opt("--aac")?.let(::File),
            opt("--lpcm-hz")?.toInt(), flag("--no-audio"), opt("--fps")?.toInt() ?: 60, opt("--duration")?.toDouble() ?: 30.0,
            opt("--name") ?: "LuxLink test", !flag("--baseline"), opt("--log"), flag("--tell-address"))
        "mira-auto" -> miraAuto(a.firstOrNull() ?: usage(), File(opt("--h264") ?: usage()), opt("--aac")?.let(::File), opt("--duration")?.toDouble() ?: 20.0)
        "dlna" -> dlna(a.getOrNull(0) ?: usage(), a.getOrNull(1) ?: usage(), opt("--seconds")?.toLong() ?: 8)
        "remote" -> remote(a.firstOrNull() ?: usage(), flag("--keys"), flag("--laser"), flag("--vol"))
        "discover" -> discover(a.filter { !it.startsWith("-") })
        "ts" -> tsFile(File(a[0]), File(a[1]), a.getOrNull(2)?.takeIf { !it.startsWith("-") }?.let(::File), a.contains("--lpcm"))
        "hcsend" -> hcsend(a.firstOrNull() ?: usage(), File(opt("--h264") ?: usage()), opt("--duration")?.toDouble() ?: 10.0)
        else -> usage()
    }
}

/** Real-time pacing: frame i is due at t0 + i/fps (no drift), on a monotonic clock. */
private fun waitUntil(us: Long) {
    while (true) {
        val d = us - nowUs()
        if (d <= 0) return
        if (d > 2000) Thread.sleep((d - 1000) / 1000) else Thread.onSpinWait()
    }
}

private fun mira(host: String?, h264: File, aac: File?, lpcmHz: Int?, noAudio: Boolean, fps: Int, duration: Double,
                 name: String, high: Boolean, logPath: String?, tellAddress: Boolean = false) {
    val aus = H264.splitAccessUnits(h264.readBytes())
    val keys = aus.count { H264.isKey(it) }
    System.err.println("stream: ${aus.size} access units (${keys} key), max ${aus.maxOf { it.size }} bytes")
    val audioMode = when { noAudio -> WfdAudio.NONE; lpcmHz != null -> WfdAudio.LPCM; else -> WfdAudio.AAC }
    val adts = if (audioMode == WfdAudio.AAC && aac != null) Adts.split(aac.readBytes()) else emptyList()
    val ended = CountDownLatch(1)
    val playing = CountDownLatch(1)
    val idr = AtomicInteger()
    val wantKey = AtomicBoolean()
    var chosen: WfdChoice? = null
    val sender = MiracastSender(MiracastSender.Config(host, name, WfdPrefs(1280, 720, fps, high, audioMode), tellAddress = tellAddress), object : MiracastSender.Events {
        override fun onStatus(status: MiracastSender.Status, detail: String) = System.err.println("status: $status $detail")
        override fun onStartMedia(choice: WfdChoice) { chosen = choice; playing.countDown() }
        override fun onIdrRequest() { idr.incrementAndGet(); wantKey.set(true) }
        override fun onEnd(reason: String) { System.err.println("ended: $reason"); ended.countDown() }
    })
    sender.start()
    if (!playing.await(70, TimeUnit.SECONDS)) { System.err.println("no PLAY"); sender.stop(); exitProcess(1) }
    val c = chosen!!
    System.err.println("negotiated ${c.mode.width}x${c.mode.height}p${c.mode.fps} ${if (c.highProfile) "CHP" else "CBP"} audio ${c.audio}")
    val stop = AtomicBoolean()
    val log = logPath?.let { File(it).printWriter() }
    // Audio thread: AAC frames (1024 samples) or LPCM 10 ms packets, paced like a capture.
    val audio = if (c.audio == WfdAudio.NONE) null else Thread {
        val t0 = nowUs()
        var i = 0L
        while (!stop.get()) {
            if (c.audio == WfdAudio.AAC) {
                if (adts.isEmpty()) break
                val due = t0 + i * 1024 * 1_000_000 / 48000
                waitUntil(due)
                sender.sendAudio(adts[(i % adts.size).toInt()], due)
            } else {
                val due = t0 + i * 10_000
                waitUntil(due)
                val pcm = ByteArray(480 * 4)
                for (k in 0 until 480) {
                    val v = (sin(2 * PI * (lpcmHz ?: 440) * (i * 480 + k) / 48000.0) * 2000).toInt()
                    pcm[4 * k] = (v shr 8).toByte(); pcm[4 * k + 1] = v.toByte()          // big-endian L
                    pcm[4 * k + 2] = (v shr 8).toByte(); pcm[4 * k + 3] = v.toByte()      // R
                }
                sender.sendAudio(pcm, due)
            }
            i++
        }
    }.apply { isDaemon = true; start() }
    val frameUs = 1_000_000L / fps
    val n = (duration * fps).toInt()
    // Start at a key frame, as an encoder does after PLAY.
    var pos = aus.indexOfFirst { H264.isKey(it) }.coerceAtLeast(0)
    val t0 = nowUs()
    var late = 0
    var jumps = 0
    for (k in 0 until n) {
        if (ended.count == 0L) break
        val due = t0 + k * frameUs
        waitUntil(due)
        val now = nowUs()
        if (now - due > frameUs / 2) late++
        // An encoder answers an IDR request with its next frame; a file can only jump to its next key frame.
        if (wantKey.getAndSet(false)) {
            var j = (pos + 1) % aus.size
            while (!H264.isKey(aus[j])) j = (j + 1) % aus.size
            pos = j
            jumps++
        }
        val au = aus[pos % aus.size]
        pos = (pos + 1) % aus.size
        sender.sendVideo(au, due, H264.isKey(au))
        log?.println("${k} ${due} ${now} ${au.size}")
    }
    stop.set(true)
    audio?.join(500)
    val st = sender.stats()
    System.err.println("sent ${st.videoFrames} video, ${st.audioFrames} audio, ${st.datagrams} datagrams, " +
        "${st.bytes / 1024} KiB, ${st.keyFrames} key, IDR requests ${idr.get()} ($jumps jumps to a key frame), late sends $late; last window ${st.pacing}")
    log?.close()
    sender.stop()
    ended.await(5, TimeUnit.SECONDS)
    println("RESULT frames=${st.videoFrames} audio=${st.audioFrames} idr_requests=${idr.get()} late=$late")
}

/** The app's one-tap flow: the remote opens Miracast on the projector and presses OK for us. */
private fun miraAuto(link: String, h264: File, aac: File?, duration: Double) {
    val p = PairingUrl.parse(link) ?: run { System.err.println("not a pairing link"); exitProcess(2) }
    val r = LuxRemoteClient(p.host, p.port, p.token, object : LuxRemoteClient.Listener {
        override fun onState(state: RemoteState) = System.err.println("front: ${state.frontState} ${state.frontName} screen=${state.screen}")
    })
    r.connect()
    Thread.sleep(500)
    val assist = org.luxmips.link.wfd.LuxMipsAssist(p.host, r)
    val t0 = System.currentTimeMillis()
    val up = assist.ensureSink()
    System.err.println("sink ready=$up after ${System.currentTimeMillis() - t0} ms (opened by us: ${assist.openedByUs})")
    if (!up) { r.close(); exitProcess(1) }
    val aus = H264.splitAccessUnits(h264.readBytes())
    val adts = aac?.let { Adts.split(it.readBytes()) }.orEmpty()
    val playing = CountDownLatch(1)
    val ended = CountDownLatch(1)
    val wantKey = AtomicBoolean()
    lateinit var sender: MiracastSender
    sender = MiracastSender(MiracastSender.Config(p.host, "LuxLink test", WfdPrefs(audio = if (adts.isEmpty()) WfdAudio.NONE else WfdAudio.AAC)),
        object : MiracastSender.Events {
            override fun onStatus(status: MiracastSender.Status, detail: String) {
                System.err.println("status: $status $detail (+${System.currentTimeMillis() - t0} ms)")
                if (status == MiracastSender.Status.ASKING) assist.confirm { playing.count == 0L || sender.choice != null }
            }
            override fun onStartMedia(choice: WfdChoice) { playing.countDown() }
            override fun onIdrRequest() { wantKey.set(true) }
            override fun onEnd(reason: String) { ended.countDown() }
        })
    sender.start()
    if (!playing.await(40, TimeUnit.SECONDS)) { System.err.println("no PLAY"); sender.stop(); assist.cleanup(); r.close(); exitProcess(1) }
    System.err.println("PLAY after ${System.currentTimeMillis() - t0} ms from the tap")
    val audio = Thread {
        val ta = nowUs(); var i = 0L
        while (ended.count > 0 && adts.isNotEmpty()) { val due = ta + i * 1024 * 1_000_000 / 48000; waitUntil(due); sender.sendAudio(adts[(i % adts.size).toInt()], due); i++ }
    }.apply { isDaemon = true; start() }
    var pos = aus.indexOfFirst { H264.isKey(it) }
    val tv = nowUs()
    for (k in 0 until (duration * 60).toInt()) {
        if (ended.count == 0L) break
        val due = tv + k * 16_667L
        waitUntil(due)
        if (wantKey.getAndSet(false)) { var j = (pos + 1) % aus.size; while (!H264.isKey(aus[j])) j = (j + 1) % aus.size; pos = j }
        val au = aus[pos]; pos = (pos + 1) % aus.size
        sender.sendVideo(au, due, H264.isKey(au))
    }
    System.err.println("stats: ${sender.stats()}")
    sender.stop()
    ended.await(5, TimeUnit.SECONDS)
    assist.cleanup()
    Thread.sleep(1500)
    System.err.println("front after cleanup: ${r.state}")
    r.close()
    audio.join(200)
}

/** Push a video link to luxdlna through the app's flow, then stop and close the renderer. */
private fun dlna(link: String, url: String, seconds: Long) {
    val p = PairingUrl.parse(link) ?: run { System.err.println("not a pairing link"); exitProcess(2) }
    val r = LuxRemoteClient(p.host, p.port, p.token, object : LuxRemoteClient.Listener {
        override fun onState(state: RemoteState) = System.err.println("front: ${state.frontState} ${state.frontName} np=${state.np}")
    })
    r.connect()
    val t0 = System.currentTimeMillis()
    val rr = org.luxmips.link.dlna.DlnaPush.push(p.host, url, r) { System.err.println("dlna: $it (+${System.currentTimeMillis() - t0} ms)") }
    var playing = false
    val end = System.currentTimeMillis() + seconds * 1000
    while (System.currentTimeMillis() < end) { Thread.sleep(1000); val st = rr.state(); if (st == "PLAYING") playing = true; System.err.println("state $st") }
    rr.stop()
    Thread.sleep(800)
    r.requestState(); Thread.sleep(400)
    if (r.state?.frontState == "app") r.closeFront()
    Thread.sleep(1500)
    System.err.println("front after: ${r.state}")
    println("RESULT dlna playing=$playing")
    r.close()
}

private fun remote(link: String, keys: Boolean, laser: Boolean, vol: Boolean) {
    val p = PairingUrl.parse(link) ?: run { System.err.println("not a pairing link"); exitProcess(2) }
    val states = java.util.concurrent.LinkedBlockingQueue<RemoteState>()
    val apps = CountDownLatch(1)
    val msgs = java.util.concurrent.LinkedBlockingQueue<Pair<String, Map<String, Any?>>>()
    val c = LuxRemoteClient(p.host, p.port, p.token, object : LuxRemoteClient.Listener {
        override fun onPaired(info: PairInfo) = println("paired: host=${info.host} mdns=${info.mdns} ip=${info.ip} port=${info.port}")
        override fun onState(state: RemoteState) { states.offer(state) }
        override fun onApps(list: List<RemoteApp>) { println("apps: " + list.joinToString { "${it.id}${if (it.ok) "" else "(off)"}" }); apps.countDown() }
        override fun onRtt(ms: Int) {}
        override fun onMessage(type: String, m: Map<String, Any?>) { println("msg: $type $m"); msgs.offer(type to m) }
        override fun onClosed(reason: String, unpaired: Boolean) = println("closed: $reason unpaired=$unpaired")
    })
    val t0 = System.nanoTime()
    c.connect()
    println("pairing took %.1f ms".format((System.nanoTime() - t0) / 1e6))
    val s0 = states.poll(5, TimeUnit.SECONDS) ?: run { println("no state"); exitProcess(1) }
    println("state: $s0")
    apps.await(5, TimeUnit.SECONDS)
    // Round trips
    val rtts = ArrayList<Int>()
    repeat(10) { c.ping(); Thread.sleep(150); if (c.rttMs >= 0) rtts.add(c.rttMs) }
    rtts.sort()
    println("rtt ms: median ${rtts.getOrNull(rtts.size / 2)} max ${rtts.lastOrNull()} (n=${rtts.size})")
    if (vol) {
        c.volume(s0.vol)                         // the same level: no audible change
        val s1 = states.poll(3, TimeUnit.SECONDS)
        println("volume echo: ${s1?.vol} muted=${s1?.muted} (was ${s0.vol} ${s0.muted})")
        if (s0.muted) c.mute(true)
    }
    if (keys) {
        // DOWN then UP on the remote device (the menu moves its focus and back), held like a finger.
        c.keyDown(Dev.REMOTE, Keys.DOWN); Thread.sleep(80); c.keyUp(Dev.REMOTE, Keys.DOWN)
        Thread.sleep(400)
        c.keyDown(Dev.REMOTE, Keys.UP); Thread.sleep(80); c.keyUp(Dev.REMOTE, Keys.UP)
        // A held key with heartbeats: 1.2 s (< the 1.5 s release), then released by us.
        c.keyDown(Dev.KEYBOARD, Keys.SHIFT); Thread.sleep(1200); c.keyUp(Dev.KEYBOARD, Keys.SHIFT)
        println("keys sent: DOWN, UP (remote), SHIFT held 1.2 s (keyboard)")
    }
    if (laser) {
        // The air mouse on a simulated hand: a slow circle of 6° for 2 s, then release.
        val out = object : AirMouse.Output {
            var n = 0
            override fun laser(x: Int, y: Int) { n++; c.laser(x, y) }
            override fun laserOff() { c.laserOff() }
            override fun move(dx: Int, dy: Int) { c.move(dx, dy) }
        }
        val air = AirMouse(out)
        val tilt = Q.axisAngle(doubleArrayOf(1.0, 0.0, 0.0), 25 * PI / 180)   // remote grip
        air.start(tilt, 0, nowUs())
        val tStart = nowUs()
        var last = tStart
        while (nowUs() - tStart < 2_000_000) {
            Thread.sleep(5)
            val t = nowUs()
            val ph = (t - tStart) / 1e6 * 2 * PI / 2
            val yaw = Q.axisAngle(doubleArrayOf(0.0, 0.0, 1.0), 6 * PI / 180 * sin(ph))
            val pitch = Q.axisAngle(doubleArrayOf(1.0, 0.0, 0.0), 4 * PI / 180 * kotlin.math.cos(ph))
            val q = Q.mul(yaw, Q.mul(tilt, pitch))
            air.update(q, doubleArrayOf(0.0, 0.0, 0.0), (t - last) / 1e6, t, 0)
            last = t
        }
        val where = msgs.poll(1, TimeUnit.SECONDS)
        air.stop(nowUs())
        println("laser: ${out.n} positions sent, last ${air.lastX},${air.lastY}; projector says ${where?.second}")
    }
    Thread.sleep(300)
    c.close()
}

private fun discover(hosts: List<String>) {
    val t0 = System.currentTimeMillis()
    val r = Mdns.discover(listOf("luxmips.local") + hosts.filter { it.endsWith(".local") })
    println("mDNS (%d ms): addresses %s".format(System.currentTimeMillis() - t0, r.addresses))
    for (d in r.display) println("  _display._tcp: ${d.instance} -> ${d.host}:${d.port} ${d.address?.hostAddress} txt=${d.txt}")
    val targets = (r.addresses.values.map { it.hostAddress } + hosts.filter { !it.endsWith(".local") }).distinct()
    for (h in targets) println("  remote /whoami $h: ${RemoteProbe.whoami(h)}")
    println("LXC2: " + Lxc2Probe.probe(targets.map { InetAddress.getByName(it) } + InetAddress.getByName("255.255.255.255")))
    println("SSDP renderers: " + Ssdp.search())
    HcListener().use { println("HCLink announcements (3 s): " + it.collect(3000)) }
}

/** Mux a stream into a .ts file, to check the muxer with ffprobe/ffmpeg. */
private fun tsFile(h264: File, out: File, aac: File?, lpcm: Boolean) {
    val aus = H264.splitAccessUnits(h264.readBytes()).take(600)
    val adts = aac?.let { Adts.split(it.readBytes()) }.orEmpty()
    val o = out.outputStream().buffered()
    val mux = org.luxmips.link.ts.TsMuxer(if (lpcm) org.luxmips.link.ts.TsMuxer.Audio.LPCM else if (adts.isNotEmpty())
        org.luxmips.link.ts.TsMuxer.Audio.AAC else org.luxmips.link.ts.TsMuxer.Audio.NONE, object : org.luxmips.link.ts.TsMuxer.Sink {
        override fun packet(pkt: ByteArray) = o.write(pkt, 0, 188)
        override fun endOfUnit() {}
    })
    var ai = 0
    for ((k, au) in aus.withIndex()) {
        val tUs = k * 16_667L
        mux.writeVideo(au, 90_000 + tUs * 9 / 100, 90_000 + tUs * 9 / 100 - 4500, H264.isKey(au), tUs)
        while (!lpcm && ai < adts.size && ai * 1024L * 1_000_000 / 48000 <= tUs) {
            mux.writeAudio(adts[ai], 90_000 + ai * 1024L * 90_000 / 48000, tUs); ai++
        }
        if (lpcm && k % 1 == 0) {
            val pcm = ByteArray(800 * 4)
            for (i in 0 until 800) { val v = (sin(2 * PI * 440 * (k * 800 + i) / 48000.0) * 2000).toInt()
                pcm[4 * i] = (v shr 8).toByte(); pcm[4 * i + 1] = v.toByte(); pcm[4 * i + 2] = (v shr 8).toByte(); pcm[4 * i + 3] = v.toByte() }
            mux.writeAudio(pcm, 90_000 + tUs * 9 / 100, tUs)
        }
    }
    o.close()
    println("wrote ${mux.packets} packets, ${mux.videoFrames} video, ${mux.audioFrames} audio, AUD dropped ${mux.audDropped}")
}

private fun hcsend(host: String, h264: File, duration: Double) {
    val aus = H264.splitAccessUnits(h264.readBytes())
    val ended = CountDownLatch(1)
    val ready = CountDownLatch(1)
    var setv: HcSetv? = null
    val s = HcLinkSender(HcLinkSender.Config(host), object : HcLinkSender.Events {
        override fun onStatus(status: String) = System.err.println("hclink: $status")
        override fun onDevice(v: HcSetv) { setv = v; ready.countDown() }
        override fun onEnd(reason: String) { System.err.println("ended: $reason"); ended.countDown() }
    })
    s.start()
    if (!ready.await(25, TimeUnit.SECONDS)) { System.err.println("no SETV"); s.close(); exitProcess(1) }
    System.err.println("SETV: $setv")
    s.sendSinf(true, 1280, 720, 2400, 1080)
    val t0 = nowUs()
    for (k in 0 until (duration * 60).toInt()) {
        waitUntil(t0 + k * 16_667L)
        val au = aus[k % aus.size]
        s.sendVideo(au, H264.isKey(au), false)
    }
    System.err.println("sent ${s.videoSent} frames, dropped ${s.videoDropped}")
    s.close()
}
