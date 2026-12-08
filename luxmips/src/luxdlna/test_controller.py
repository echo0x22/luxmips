#!/usr/bin/env python3
"""Exercise a local or remote DLNA network test receiver using async-upnp-client."""
import argparse
import asyncio
from contextlib import AsyncExitStack
from pathlib import Path
import json
import re
import subprocess
import tempfile
from urllib.parse import urlsplit

from aiohttp import web
from async_upnp_client.aiohttp import AiohttpNotifyServer, AiohttpRequester
from async_upnp_client.client_factory import UpnpFactory
from async_upnp_client.exceptions import UpnpActionError
from async_upnp_client.profiles.dlna import DmrDevice
from async_upnp_client.search import async_search

HERE = Path(__file__).resolve().parent
DEVICE_TYPE = "urn:schemas-upnp-org:device:MediaRenderer:1"


async def peer(udn, host, clip, confirmation=None):
    async with AsyncExitStack() as cleanup:
        urls = []

        async def found(response):
            if response.get("usn", "").split("::")[0] == udn:
                urls.append(response["location"])

        await async_search(found, source=(host, 0), search_target=DEVICE_TYPE, timeout=3)
        assert urls, "no multicast M-SEARCH response for our renderer identity"
        requester = AiohttpRequester()
        device = await UpnpFactory(requester).async_create_device(urls[0])
        assert device.device_type == DEVICE_TYPE and device.udn == udn
        assert device.friendly_name == "LuxMIPS DLNA network test"
        assert len(device.all_services) == 3
        print("SSDP M-SEARCH found the test MediaRenderer, device and 3 service descriptions validated.")
        notify = AiohttpNotifyServer(requester, (host, 0))
        await notify.async_start_server()
        cleanup.push_async_callback(notify.async_stop_server)
        dmr = DmrDevice(device, notify.event_handler)
        events = asyncio.Queue()
        mixer = asyncio.Queue()

        def track(service, fields):
            for field in fields:
                if field.name == "TransportState":
                    events.put_nowait(field.value)
                if field.name in ("Volume", "Mute"):
                    mixer.put_nowait((field.name, field.value))

        async def expect(state):
            async with asyncio.timeout(10):
                while (await events.get()) != state:
                    pass

        async def mixer_event(name, expected):
            async with asyncio.timeout(5):
                while (await mixer.get()) != (name, expected):
                    pass

        dmr.on_event = track
        assert await dmr.async_subscribe_services()
        cleanup.push_async_callback(dmr.async_unsubscribe_services)
        await expect("NO_MEDIA_PRESENT")
        connection = device.service("urn:schemas-upnp-org:service:ConnectionManager:1")
        caps = await connection.action("GetProtocolInfo").async_call()
        assert "http-get:*:video/mp4:*" in caps["Sink"] and not caps["Source"]
        rc = device.service("urn:schemas-upnp-org:service:RenderingControl:1")
        args = {"InstanceID": 0, "Channel": "Master"}
        initial_volume = (await rc.action("GetVolume").async_call(**args))["CurrentVolume"]
        assert initial_volume == 16 and not (await rc.action("GetMute").async_call(**args))["CurrentMute"]
        assert dmr.has_volume_level and dmr.has_volume_mute
        try:
            await dmr.async_set_volume_level(0.2)
        except UpnpActionError as error:
            assert error.error_code == 606
        else:
            raise AssertionError("changed volume before approval")
        assert (await rc.action("GetVolume").async_call(**args))["CurrentVolume"] == initial_volume
        try:
            await dmr.async_set_transport_uri("file:///invalid", "invalid", "")
        except UpnpActionError as error:
            assert error.error_code == 714
        else:
            raise AssertionError("accepted a file: URI")
        app = web.Application()
        requests = []

        stalled = asyncio.Event()
        release_stall = asyncio.Event()
        disconnected = asyncio.Event()

        async def recoverable_source(req):
            if stalled.is_set():
                return web.FileResponse(clip["silent"], headers={"Content-Type": "video/mp4"})
            response = web.StreamResponse(headers={"Content-Type": "video/mp4"})
            await response.prepare(req)
            stalled.set()
            try:
                await release_stall.wait()
            finally:
                disconnected.set()
            return response

        live_done = asyncio.Event()

        async def live_source(req):
            response = web.StreamResponse(headers={"Content-Type": "video/mp2t"})
            await response.prepare(req)
            await response.write(clip["ts"].read_bytes())
            await live_done.wait()
            return response

        async def playlist(req):
            body = "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:0\n#EXTINF:4,\nsegment.ts\n"
            if req.match_info["kind"] == "vod":
                body += "#EXT-X-ENDLIST\n"
            return web.Response(text=body, content_type="application/vnd.apple.mpegurl")

        async def segment(req):
            return web.FileResponse(clip["ts"], headers={"Content-Type": "video/mp2t"})

        async def serve(req):
            requests.append(req.method)
            return web.FileResponse(clip[req.match_info["codec"]], headers={"Content-Type": "video/mp4"})

        app.router.add_get("/{codec:aac|opus|silent}.mp4", serve)
        app.router.add_get("/recover.mp4", recoverable_source)
        app.router.add_get("/live.ts", live_source)
        app.router.add_get("/{kind:vod|live}.m3u8", playlist)
        app.router.add_get("/segment.ts", segment)
        cleanup.callback(live_done.set)
        runner = web.AppRunner(app, handler_cancellation=True)
        await runner.setup()
        cleanup.push_async_callback(runner.cleanup)
        cleanup.callback(release_stall.set)
        await web.TCPSite(runner, host, 0).start()
        base = f"http://{host}:{runner.addresses[0][1]}"
        uri = f"{base}/aac.mp4?source=demo&part=1"
        title = 'H.264 <demo> & "music"'
        avt = device.service("urn:schemas-upnp-org:service:AVTransport:1")
        async def durations(expected):
            pos = await avt.action("GetPositionInfo").async_call(InstanceID=0)
            media = await avt.action("GetMediaInfo").async_call(InstanceID=0)
            actual = pos["TrackDuration"], media["MediaDuration"]
            assert actual == (expected, expected), (actual, expected)
        await dmr.async_set_transport_uri(uri, title)
        await durations("0:00:00")
        await expect("STOPPED")
        assert (dmr.current_track_uri, dmr.media_title) == (uri, title)
        metadata = device.service("urn:schemas-upnp-org:service:AVTransport:1").state_variable("CurrentTrackMetaData").value

        # A second control point joining after SetURI gets its own initial GENA
        # snapshot. It has no cached actions or locally constructed metadata.
        observer_device = await UpnpFactory(requester).async_create_device(urls[0])
        observer_notify = AiohttpNotifyServer(requester, (host, 0))
        await observer_notify.async_start_server()
        cleanup.push_async_callback(observer_notify.async_stop_server)
        observer = DmrDevice(observer_device, observer_notify.event_handler)
        got_uri = asyncio.Event()

        def observed(service, fields):
            if any(field.name == "CurrentTrackURI" for field in fields):
                got_uri.set()

        observer.on_event = observed
        assert await observer.async_subscribe_services()
        cleanup.push_async_callback(observer.async_unsubscribe_services)
        await asyncio.wait_for(got_uri.wait(), 4)
        assert (observer.av_transport_uri, observer.current_track_uri, observer.media_title) == (uri, uri, title)
        await dmr.async_play()
        await expect("TRANSITIONING")
        if confirmation:
            assert "GET" not in requests
            confirmation.write(b"OK\n")
            await confirmation.drain()
        await expect("PLAYING")
        assert (await avt.action("GetTransportInfo").async_call(InstanceID=0))["CurrentTransportState"] == "PLAYING"
        assert (await avt.action("GetPositionInfo").async_call(InstanceID=0))["TrackURI"] == uri
        await durations("0:00:04")
        observer_avt = observer_device.service("urn:schemas-upnp-org:service:AVTransport:1")
        async with asyncio.timeout(4):
            while (observer_avt.state_variable("CurrentTrackDuration").value,
                   observer_avt.state_variable("CurrentMediaDuration").value) != ("0:00:04", "0:00:04"):
                await asyncio.sleep(.02)
        await dmr.async_mute_volume(True)
        await mixer_event("Mute", True)
        await dmr.async_set_volume_level(0.4)
        await mixer_event("Volume", 12)
        assert (await rc.action("GetVolume").async_call(**args))["CurrentVolume"] == 12
        assert (await rc.action("GetMute").async_call(**args))["CurrentMute"]
        await dmr.async_mute_volume(False)
        await mixer_event("Mute", False)
        assert (await rc.action("GetVolume").async_call(**args))["CurrentVolume"] == 12
        await dmr.async_stop()
        await expect("STOPPED")
        assert (await avt.action("GetTransportInfo").async_call(InstanceID=0))["CurrentTransportState"] == "STOPPED"
        await durations("0:00:04")  # Stop preserves the assigned resource.
        await dmr.async_set_transport_uri(f"{base}/opus.mp4", "Generated H.264 + Opus")
        await durations("0:00:00")
        await expect("STOPPED")
        await dmr.async_play()
        await expect("PLAYING")
        await expect("STOPPED")  # natural EOF after replay, no Stop action
        info = await avt.action("GetTransportInfo").async_call(InstanceID=0)
        assert info["CurrentTransportStatus"] == "OK"
        # This origin sends headers and no video. Stop cancels the pending
        # read, and the same assigned URI serves a real file on the next Play.
        await dmr.async_set_transport_uri(f"{base}/recover.mp4", "Recoverable source", "")
        await expect("STOPPED")
        await dmr.async_play()
        await asyncio.wait_for(stalled.wait(), 4)
        await durations("0:00:00")
        await dmr.async_stop()
        await asyncio.wait_for(disconnected.wait(), 4)
        await expect("STOPPED")
        await dmr.async_play()
        await expect("PLAYING")
        await durations("0:00:01.750")
        release_stall.set()
        await expect("STOPPED")
        await durations("0:00:01.750")
        assert (await avt.action("GetTransportInfo").async_call(InstanceID=0))["CurrentTransportStatus"] == "OK"
        await dmr.async_set_transport_uri(f"{base}/live.ts", "Live channel", "")
        await durations("0:00:00")
        await expect("STOPPED")
        await dmr.async_play()
        await expect("PLAYING")
        await durations("0:00:00")  # This chunked transport stream is still open.
        for kind, expected in [("vod", "0:00:04"), ("live", "0:00:00")]:
            await dmr.async_set_transport_uri(f"{base}/{kind}.m3u8", "HLS playlist", "")
            await expect("STOPPED")
            await durations("0:00:00")
            await dmr.async_play()
            await expect("PLAYING")
            await durations(expected)
        await dmr.async_set_transport_uri("", "", metadata)
        await expect("NO_MEDIA_PRESENT")
        await durations("0:00:00")
        assert not dmr.current_track_uri and dmr.media_title is None
        assert "GET" in requests
        print("A late subscriber received the current URI/title. Stop cancelled a stalled HTTP source; replay of the same URI passed.")
        print("Track and media durations via SOAP/GENA: MP4, Stop and replay, fractional timing, live TS, VOD/live HLS and clear passed.")
        print("GENA initial and transport events, mixer get/set and authorization, URI rejection, AAC/Opus playback, Stop and EOF passed.")
        if confirmation:
            print("Approval required before the first media GET.")


async def check(iface, clip, qemu):
    command = ["qemu-mipsel", "-cpu", "74Kf", HERE / "build/luxdlna-nettest"] if qemu else [HERE / "build/luxdlna-host"]
    renderer = await asyncio.create_subprocess_exec(
        *command, iface, HERE / "build/www",
        stdin=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.PIPE,
    )
    try:
        lines = []
        while True:
            line = await asyncio.wait_for(renderer.stderr.readline(), 10)
            if not line:
                raise RuntimeError("renderer exited: " + "".join(lines))
            lines.append(line.decode())
            if match := re.search(r"luxdlna: (uuid:[-a-f0-9]+) (http://\S+)", lines[-1]):
                udn, host = match[1], urlsplit(match[2]).hostname
                break
        await peer(udn, host, clip, renderer.stdin)
    finally:
        if renderer.returncode is None:
            renderer.terminate()
        try:
            _, tail = await asyncio.wait_for(renderer.communicate(), 10)
        except TimeoutError:
            renderer.kill()
            await renderer.wait()
            raise
    stats = re.findall(rb"ended shown=(\d+) errors=(\d+)", tail)
    assert len(stats) == 7 and all(int(e) == 0 for _, e in stats), tail
    shown = [int(n) for n, _ in stats]
    assert min(shown[:2]) > 0 and shown[2] == 0 and min(shown[3:]) > 0, tail
    pcm = re.search(rb"AAC frames=(\d+) peak=(\d+); Opus frames=(\d+) peak=(\d+)", tail)
    assert pcm and all(int(n) > 0 for n in pcm.groups()), tail
    packets = [int(n) for n in re.findall(rb"audio_packets=(\d+)", tail)]
    assert len(packets) == 7 and min(packets[:2]) > 0 and packets[2:] == [0] * 5, tail
    print("SIM presenter, shown/errors per session:", [(int(n), int(e)) for n, e in stats])
    print(pcm.group().decode())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("interface", help="IPv4 multicast-capable test interface")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--qemu-mips", action="store_true", help="Run the MIPS network test binary with qemu-user")
    mode.add_argument("--remote-udn", metavar="uuid:…", help="Test the specified network-test receiver already running on another machine")
    options = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="luxdlna-test-") as tmp:
        media = {codec: Path(tmp) / f"{codec}.mp4" for codec in ("aac", "opus")}
        for codec, output in media.items():
            subprocess.run(["ffmpeg", "-loglevel", "error", "-f", "lavfi", "-i",
                            "testsrc2=size=320x192:rate=20", "-f", "lavfi", "-i",
                            "sine=frequency=440:sample_rate=48000", "-af", "volume=0.05", "-t", "4",
                            "-c:a", "aac" if codec == "aac" else "libopus", "-c:v",
                            "libx264", "-profile:v", "baseline", "-tune", "zerolatency",
                            "-x264-params", "keyint=20:bframes=0", "-movflags", "+faststart", output], check=True)
        media["silent"] = Path(tmp) / "silent.mp4"
        subprocess.run(["ffmpeg", "-loglevel", "error", "-i", media["aac"], "-an", "-t", "1.75",
                        "-c:v", "copy", "-movflags", "+faststart", media["silent"]], check=True)
        media["ts"] = Path(tmp) / "live.ts"
        subprocess.run(["ffmpeg", "-loglevel", "error", "-i", media["aac"], "-an", "-c:v", "copy",
                        "-f", "mpegts", media["ts"]], check=True)
        if options.remote_udn:
            addresses = json.loads(subprocess.check_output(["ip", "-j", "-4", "address", "show", "dev", options.interface]))
            source_ip = addresses[0]["addr_info"][0]["local"]
            asyncio.run(peer(options.remote_udn, source_ip, media))
        else:
            asyncio.run(check(options.interface, media, options.qemu_mips))
