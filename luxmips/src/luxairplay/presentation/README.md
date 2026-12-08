# Headless AirPlay group

LuxMenu launches `/usr/local/bin/luxairgroup --headless`. The group supervises the audio, Classic Video, Bonjour publisher and screen-mirroring processes. The menu owns the screen and remote. The group neither opens an input device nor takes a VT.

`/run/luxairgroup.state` is an atomic owner-only file. Its fields are `state`, `peer`, `pin` and, after a fresh state publication from the listening mirror process, `mirror=ready`. The group draws a four-digit decimal PIN from Kernel getrandom with rejection sampling. All waiting, consent and playback states carry those same four characters, including leading zeroes. Returning to Cast draws another code. A one-digit discriminator in the private lock prevents immediate reuse without retaining the complete previous PIN. Audio and mirror receive a fresh read-only anonymous pipe on fd 3 for each spawn. The environment contains `LUXAIR_PIN_FD=3`. The pipe contains four ASCII digits, LF and EOF. Classic gets `PIN NNNN` plus LF on its private bidirectional control channel. A respawn uses the current group code. Audio and mirror state files from a previous process generation are ignored. A newly launched audio or mirror receiver reporting an incompatible password is stopped for that Cast opening.

Classic Video advertises after its receiver emits READY. Its stable service identifier uses the Wi-Fi MAC with locally administered unicast bits and the last three octets XORed with ASCII MP4. Both the HTTP server and the TXT publisher get the same result. The Wi-Fi interface address and the other receivers' identifiers are independent of this transform.

| Input or event | Group action |
| --- | --- |
| Classic REQUEST | Publish ask with the sender IPv4. |
| SIGUSR1 during a Classic offer | Publish starting and wait for `state=app` with the group's PID in `/run/luxmenu.front`. Only then send ALLOW to the receiver. Its own process group's decoder lock advances the state to playing. |
| Mirror asking | Keep the group PIN visible for entry on the phone. |
| Mirror starting | Publish starting, wait for the same menu acknowledgement, then send SIGUSR1 directly to the mirror. Its first-frame feedback advances the group to playing. |
| SIGUSR2 | Decline the pending offer or stop the active receiver session and restore availability. |
| SIGTERM | Remove group state and signal every child. Escalate survivors to SIGKILL after 650 ms and finish the reap loop by 850 ms. |

An ordinary new pairing challenge and each atomic replacement leave the mirror PID intact. The group can restart it after child exit, local cancellation or simultaneous Classic playback. A previously enrolled phone still proves ownership of its saved key during pair verification.

## Local verification

```sh
make -C luxmips/src/luxairplay/presentation check
```

The signal tests run both the host build and production MIPS binary under qemu-mipsel binfmt. Coverage includes stale child state, exact per-child pipe payload and EOF, stable display state across replacements, rotation on re-entry, withholding ALLOW/ACK for the wrong foreground PID, denial, playback stop, and teardown with all four children stopped.

The integration test needs pyatv, srptools 1.0.1, the built MIPS services and a silent clip. It fetches the hash-checked Classic sender before creating its private user, mount and network namespaces. Set `CLASSIC_SENDER` to a previously downloaded copy for an offline run. From this directory, with the Python dependencies active:

```sh
make -C ../video build/silent.mp4
python3 test_stack.py --paired-mirror
```

The test uses the receiver and renderer built by `make -C ../mirroring`. Set `MIRROR_STAGE=/absolute/staging/root` to test a packaged pair. It verifies audio RTSP Digest, Classic HTTP Digest, silent MP4 playback after local consent, and pyatv PIN pairing followed by signed verification on a fresh TCP connection. It resolves actual Bonjour records and compares Classic TXT with server-info and mirror RAOP with AirPlay. It then reopens Cast and submits the expired PIN and the new PIN to all three receivers.

For a physical Classic MP4 trial, open Cast and run these commands from the workspace root on a client on the same Wi-Fi. Supply the four digits shown in Cast at the hidden password prompt. Press OK on the local video request.

```sh
make -C luxmips/src/luxairplay/video build/silent.mp4
python3 luxmips/src/luxairplay/video/tests/sender.py luxmips.local luxmips/src/luxairplay/video/build/silent.mp4
```

The sender reports position, duration and return to idle. The iPhone screen-mirroring trial uses the separate Screen Mirroring picker and the LuxMIPS Screen Mirroring service on TCP 7100.
