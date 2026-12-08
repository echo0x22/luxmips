# Passive UART capture across USB reenumeration — 2026-11-16

`scripts/vf320sh.py` supports an explicit passive-listen option:

```sh
scripts/vf320sh.py --uart /dev/serial/by-id/EXACT_EXISTING_ADAPTER_NAME \
  --listen 90 --follow-reenumeration --no-color --log CAPTURE_LOG
```

Replace the path with the existing adapter's exact by-id link. With `--uart`
auto-selection, the tool pins the selected port's one unambiguous by-id alias.
It refuses missing or ambiguous aliases; it never switches to a different
adapter just because that adapter acquired `/dev/ttyUSB0`.

The follower compares the resolved node path and device/inode identity, and
checks kernel HUP/ERR/NVAL through `UartTransport`. A changed symlink, replaced
node, missing adapter, EOF or read error closes the old descriptor. Reconnects
go only through the existing `UartTransport.connect()` on that pinned alias;
pre/post node and fd identities are checked again. Another process holding the
port causes a bounded wait, never termination of that process. Ordinary silence
and POLLIN do not trigger reconnects.

The original monotonic listen deadline covers missing-device waits and repeated
open failures; it is never restarted. The underlying UART receive timeout now
also uses monotonic time. Gap/resume events and final connection state go to
stderr and the session log. Bytes transmitted while the adapter was absent
cannot be recovered; the gap is reported explicitly.

This option cannot be combined with reset, TX, commands, raw mode, file upload,
OS selection, HTTP or discovery actions. It sends no bytes and never invokes
reset/BREAK or modifies pinmux. Reopening uses the established safe UART setup,
which clears modem lines without asserting/pulsing them. Normal listen behavior
without this explicit option is unchanged. The listener must start with a
connected adapter; this option does not guess an adapter that was absent at
startup.

Host-only tests use disposable symlinks, fake character-device metadata, fake
clock/transport and mocked kernel polling; no TTY is opened. All14 follower
cases pass, along with7 existing BREAK cases,13 CLI discovery cases and Python
compilation. Coverage includes idle, changing `/dev/ttyUSB0` to another node,
missing/reappearing alias, same-name inode replacement, EOF/HUP, another owner,
open failures, retarget during open, fixed deadline, exact CLI routing and
passive-only argument validation.

```sh
python3 -m unittest discover -s scripts/tests -p 'test_vf320_uart*.py' -v
python3 -m unittest discover -s scripts/tests -p test_vf320_discovery.py -q
python3 -m py_compile scripts/vf320sh.py scripts/tests/test_vf320_uart_follow.py
```
