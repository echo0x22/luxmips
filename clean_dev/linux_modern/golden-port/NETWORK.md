# Linux network control component

`vf320-net` and `libvfnetwork` implement Linux wpa_supplicant control without
starting a daemon, loading a driver, changing a rootfs, or contacting a service
implicitly. The program requires an explicit UNIX control-socket path.

```sh
build/mips/vf320-net --control /run/wpa_supplicant/wlan0 status
build/mips/vf320-net --control /run/wpa_supplicant/wlan0 scan
build/mips/vf320-net --control /run/wpa_supplicant/wlan0 watch
build/mips/vf320-net --control /run/wpa_supplicant/wlan0 \
  --ssid 'Example network' --mode psk --secret-fd 3 connect 3</private/passphrase
```

These are launch interfaces, not commands executed on the projector. `--mode`
accepts explicit open, WPA-PSK and SAE profiles. SAE requires management-frame
protection. A PSK may be an 8..63-byte passphrase or a 64-digit hexadecimal PSK.
SSID bytes are hex-encoded on the control wire. A quoted password is sent with its
literal bytes, including quotes and backslashes, as expected by wpa_supplicant.
Secret values are absent from process arguments and application logs.
The caller should also protect the input secret file. `--save` is the only path
that requests supplicant `SAVE_CONFIG`.

## Semantics

- Command replies and unsolicited events use distinct connected datagram
  sockets. A monotonic command deadline retires both sockets on transport error;
  later commands open a fresh local endpoint. A late reply cannot become the
  reply to another command.
- Event parsing accepts an optional interface prefix and parses the priority
  envelope. It does not assume an event always starts at byte three.
- Link state and scan state are separate. Scanning does not erase a connected
  state or report a disconnection. STATUS parsing commits atomically; invalid,
  duplicate or truncated data do not partly update the current state.
- A scan line that cannot be parsed (an access point controls its own line, for
  example flags longer than the 159-character field) is skipped whole. The other
  access points are kept and `truncated` reports the list as incomplete. A reply
  without a single usable line is still an error and leaves the previous list.
- New profiles are configured before selection. Configuration failure removes
  only the newly created profile. Failed/timed-out association also reselects
  the previous network when its id was known. An incomplete rollback is reported.
  Existing profiles are never deleted wholesale.
- A terminal authentication event is consumed before an incidental STATUS
  refresh can overwrite it. A reported connection requires STATUS confirmation
  for the new network id. Association, DHCP address, route and Internet reachability
  remain separate facts; this component does not run a DHCP client.
- Scan results retain up to 256 entries, binary SSIDs and original security
  flags, with explicit truncation. No encryption mode is inferred from a name.

`include/vfnet.h` is the reusable API. It is single-threaded: one control object
belongs to one event loop. UI/session integration is separate from the CLI.

## Evidence and validation

Golden function `0x801cda10` is corroborated by its event-loop body and
`wifi_ctrl_thread` / `WLAN CONNECTED SUCCESS` cross-references. It compares event
text at offset three and gates connected handling on the connecting flag.
Canonical `hccast/source/wifi_mgr/hccast_wifi_ctrl.c` and `hccast_wifi_mgr.h`
provide the command/state boundary. The new implementation preserves the
supplicant wire interface and improves state/error handling; it does not copy
the original threading, global flags or debug logging of parameter values.

The state tests and actual UNIX-datagram integration pass natively, under
ASan/UBSan, and with the static MIPS executable in qemu-mipsel. They exercise
binary SSIDs, quoting, PSK/SAE, scan failure, authentication failure, rollback,
truncated/NUL replies and a delayed response delivered during a new request.
Only synthetic fixture credentials are used. A host wpa_supplicant `none`
driver test could not start because this execution environment denies PF_PACKET
socket creation; it did not exercise a real wireless interface.

**Not verified:** device supplicant compatibility, actual RTL8733BU association,
DHCP coordination, P2P concurrency and radio reconnect performance. No device,
network-interface configuration or recovered identity was used in these tests.
