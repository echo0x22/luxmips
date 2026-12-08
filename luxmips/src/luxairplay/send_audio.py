#!/usr/bin/env python3
"""Play a local WAV with pyatv through the named projector's advertised RAOP service."""
import argparse
import asyncio
import getpass
from hashlib import sha256
import ipaddress
import socket
from pathlib import Path

import pyatv
from pyatv.const import Protocol
from pyatv.conf import AppleTV, ManualService
from zeroconf import IPVersion, Zeroconf, ServiceBrowser
from queue import Queue, Empty
import time


def discover(address, wait):
    service_type = '_raop._tcp.local.'
    found = Queue()
    class Listener:
        def add_service(self, z, t, name):
            if name.casefold().endswith('@luxmips audio.' + service_type):
                found.put(name)
        update_service = add_service
        def remove_service(self, z, t, name): pass
    with Zeroconf(ip_version=IPVersion.V4Only) as z:
        browser = ServiceBrowser(z, service_type, Listener())
        deadline = time.monotonic()+wait
        try:
            while time.monotonic()<deadline:
                try: name=found.get(timeout=max(.01,deadline-time.monotonic()))
                except Empty: break
                info=z.get_service_info(service_type,name,timeout=2000)
                if info and address in info.parsed_addresses():
                    device=AppleTV(ipaddress.IPv4Address(address),'LuxMIPS Audio')
                    device.add_service(ManualService(name.partition('@')[0], Protocol.RAOP, info.port, info.decoded_properties))
                    return device
        finally:
            browser.cancel()
    raise RuntimeError(f'LuxMIPS Audio was not advertised on {address}')



async def send(host, path, password, wait=5):
    address = str(ipaddress.IPv4Address(socket.gethostbyname(host)))
    loop = asyncio.get_running_loop()
    config=await asyncio.to_thread(discover,address,wait)
    service = config.get_service(Protocol.RAOP)
    service.password = password
    print(f'RAOP {config.name} at {address}:{service.port}, sender SHA-256 {sha256(path.read_bytes()).hexdigest()}', flush=True)
    client = await pyatv.connect(config, loop, protocol=Protocol.RAOP)
    try:
        await client.audio.set_volume(65)
        await client.stream.stream_file(str(path))
    finally:
        closing = client.close()
        if closing:
            await asyncio.gather(*closing)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('wav',type=Path)
    ap.add_argument('--host',default='luxmips.local')
    ap.add_argument('--pin-file',type=Path,help='read the displayed session password from this private file')
    a=ap.parse_args()
    pin = a.pin_file.read_text().strip() if a.pin_file else getpass.getpass('AirPlay password on projector: ')
    if not (len(pin)==6 and pin.isascii() and pin.isdigit()):
        ap.error('expected six decimal digits')
    asyncio.run(send(a.host,a.wav,pin))


if __name__ == '__main__':
    main()
