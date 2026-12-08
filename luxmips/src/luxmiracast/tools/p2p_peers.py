#!/usr/bin/env python3
"""Laptop side: ask NetworkManager's Wi-Fi P2P device to search and list the peers it sees
(name, address, WFD IEs). No configuration is changed; the search stops at the end.
usage: p2p_peers.py [SECONDS]"""
import sys, time
import gi
gi.require_version("Gio", "2.0")
from gi.repository import Gio, GLib

NM = "org.freedesktop.NetworkManager"
bus = Gio.bus_get_sync(Gio.BusType.SYSTEM)


def call(path, iface, method, args=None, sig=None):
    return bus.call_sync(NM, path, iface, method, args, GLib.VariantType(sig) if sig else None,
                         Gio.DBusCallFlags.NONE, 20000, None)


def prop(path, iface, name):
    return call(path, "org.freedesktop.DBus.Properties", "Get", GLib.Variant("(ss)", (iface, name)), "(v)")[0]


def wfd_info(ies):
    """WFD device information subelement -> (type, available, port)"""
    b = bytes(ies)
    i = 0
    while i + 3 <= len(b):
        sid, ln = b[i], b[i + 1] << 8 | b[i + 2]
        if sid == 0 and ln >= 6:
            info, port = b[i + 3] << 8 | b[i + 4], b[i + 5] << 8 | b[i + 6]
            kind = ["source", "primary sink", "secondary sink", "source/primary sink"][info & 3]
            return "%s, %s, RTSP %d" % (kind, "available" if (info >> 4) & 3 == 1 else "busy", port)
        i += 3 + ln
    return "none"


secs = float(sys.argv[1]) if len(sys.argv) > 1 else 30
devs = call("/org/freedesktop/NetworkManager", NM, "GetDevices", None, "(ao)")[0]
p2p = [d for d in devs if prop(d, NM + ".Device", "DeviceType") == 30]   # NM_DEVICE_TYPE_WIFI_P2P
if not p2p:
    sys.exit("no Wi-Fi P2P device in NetworkManager")
dev = p2p[0]
call(dev, NM + ".Device.WifiP2P", "StartFind", GLib.Variant("(a{sv})", ({"timeout": GLib.Variant("i", int(secs))},)))
t0 = time.time()
seen = {}
while time.time() - t0 < secs:
    for pp in prop(dev, NM + ".Device.WifiP2P", "Peers"):
        if pp in seen:
            continue
        try:
            seen[pp] = (prop(pp, NM + ".WifiP2PPeer", "Name"), prop(pp, NM + ".WifiP2PPeer", "HwAddress"),
                        wfd_info(prop(pp, NM + ".WifiP2PPeer", "WfdIEs")))
            print("%5.1f s  %-28s %s  WFD: %s" % ((time.time() - t0,) + seen[pp]), flush=True)
        except GLib.Error:
            pass
    time.sleep(1)
try:
    call(dev, NM + ".Device.WifiP2P", "StopFind")
except GLib.Error:
    pass
print("%d peers" % len(seen))
