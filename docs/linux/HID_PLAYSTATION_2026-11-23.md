# DualSense through hid-playstation, and one pad map for every program (2026-11-23)

**Status:** the rebuilt programs and `53-hid.sh` (step 1 of the install order below) were
installed on 23 November and run on the installed kernel, where the controller stays on
`hid-generic`. **The kernel candidate has not run on the projector**, and no controller has been
tried with the new programs on either driver.

## Why

Until now a DualSense was bound by `hid-generic`, which reports its buttons with the wrong evdev
codes (cross arrives as `0x131`, the right stick as `ABS_Z`/`ABS_RZ`). Every program carried the
measured table and its own copy of the parser for luxpad's map file: six games and the menu,
seven copies. A bounds bug in that parser had to be fixed once per copy.

Two changes remove the cause:

1. **Kernel candidate with `hid-playstation`**, so the controller reports the standard gamepad
   codes (`BTN_SOUTH`, right stick `ABS_RX`/`ABS_RY`).
2. **`luxmips/src/luxpadmap.h`**, one header that every program uses to decide which code is
   which control and which input device is a controller at all.

## Kernel candidate

`clean_dev/linux_modern/artifacts/linux-mainline-drm1-hidps/` (build tree
`worktrees/linux-drm-hidps`, a reflink copy of `worktrees/linux-drm`; the original tree, from which
the installed kernel was built, is untouched).

- Release string is still `7.4.0-rc2-vf320-drm1`. Config delta, complete (`repro/config.diff`):
  `CONFIG_HID_PLAYSTATION=m`, `CONFIG_LEDS_CLASS_MULTICOLOR=m`, `CONFIG_POWER_SUPPLY=y`.
- **A new kernel image is required, not just a module:** the driver selects `POWER_SUPPLY`,
  which is `bool`, so its code is linked into vmlinux (+33 KB). `hid-playstation.ko` cannot load
  on the installed kernel (five symbols missing); the boot script's `modprobe` then fails quietly
  and the controller stays on `hid-generic`.
- **The installed modules stay valid** (`abi-audit.json`): the copy started from a tree whose
  `vmlinux.bin` hashes the same as the installed drm1 artifact; 10687 exported symbols before,
  10734 after, none lost, **no CRC changed**. All 450 modules of the drm1 tree (8733bu, snd-vf320,
  hc16xx-ir, rc-vf320 included) and the out-of-tree `hc16xx-hdmirx.ko`, `uinput.ko` and
  `snd-vf320.ko` on the host import only unchanged symbols. 446 in-tree modules are
  byte-identical to drm1. The DTB is byte-identical.
- What differs: `vmlinux.uImage` (entry `0x80961e64`), and three modules in
  `modules-hidps.tar.gz`: `hid-playstation.ko` (new), `led-class-multicolor.ko` (new) and `hid.ko`
  (its quirk table now names the controller; same imports as the installed `hid.ko`, so it also
  loads on the old kernel). `hc16xx_fb.ko` in this build differs from the drm1 artifact only
  because `hcfb.c` in the tree is newer than that artifact; it is not part of this change and is
  not in the tarball.
- Force feedback (`PLAYSTATION_FF`) is off: nothing uses rumble.

### What the driver changes on the device

A DualSense becomes **three** input devices instead of one:

| Device | Reports | How programs treat it |
|---|---|---|
| controller | `BTN_SOUTH`.. buttons, sticks `ABS_X/Y` + `ABS_RX/RY`, triggers `ABS_Z/RZ`, D-pad hat | the controller |
| "Motion Sensors" | accelerometer and gyro on `ABS_X`..`ABS_RZ`, at the full USB report rate | closed by every reader (`luxpad_is_motion_sensor`) |
| "Touchpad" | finger position, click as `BTN_LEFT` | only its click, as the touchpad button (luxcube, luxspd); otherwise not opened |

Before this change luxdoom took the first device with any axis as the controller, and luxretro
and luxpsx took any device with `ABS_X`/`ABS_Y`: with the new driver the accelerometer would have
been read as a stick held in one direction. That is fixed by the header, and is the reason the
kernel must not be installed without the rebuilt programs.

## luxpadmap.h

`luxmips/src/luxpadmap.h`, header-only, C and C++. Sources of a mapping, first match per control:

1. luxpad's file `/var/lib/luxmips/pad-VVVV-PPPP.map` when the controller is on `hid-generic`.
   A controller on another driver reads `pad-VVVV-PPPP.<driver>.map`, so **the existing DualSense
   map on the stick is ignored once the controller is on hid-playstation** (it holds hid-generic
   codes) and needs no clean-up.
2. A Sony controller (vendor `054c`) on `hid-generic`: the DualSense layout measured on
   2026-11-16.
3. Anything else: the evdev gamepad convention, with the right stick on `ABS_RX`/`ABS_RY` when
   the device has that pair and on `ABS_Z`/`ABS_RZ` when it does not. For another maker's pad on
   `hid-generic` this is a guess that a luxpad map corrects. (Before, four games and the menu
   gave every pad the DualSense table and luxretro/luxpsx gave it only to the DualSense.)

File lines whose axis code would index outside the axis tables, or whose key code is impossible,
are skipped in one place.

Users: luxcube, luxspd, luxanti, luxdoom, luxretro, luxpsx, luxpad, and the menu
(`luxmenu/input_dev.c`). Readers that only skip the motion sensors: luxvol, luxplay, luxmiracast,
luxcast (`lxsess.c`, `lxrx.c`), luxremote (`screen.c`). luxterm already asks for `EV_KEY` and keeps
its own two-driver table.

Behaviour kept as it was on `hid-generic`; two deliberate differences:

- "The controller was used" (legend switching in luxcube and luxanti) now looks at the stick
  axes of the map instead of excluding `ABS_RX`/`ABS_RY` by number. Same result on hid-generic,
  correct on hid-playstation where those two are the right stick.
- luxpad recognises a trigger by its rest position (at the low end of its range) instead of by
  axis number, and saves under the driver-specific name. Four faults in its recording loop are
  fixed as well: devices were read blocking (the ring stopped pulsing and BACK was dead after
  the first controller event), a D-pad on the hat axes could not be recorded (axis filter
  `< 16`), rest positions were read before usbhid had delivered a report, and on hid-playstation
  the "touchpad" step waited for a button the controller device does not have.

On hid-playstation the touchpad click reaches luxcube and luxspd (legend while held). In luxdoom
and luxanti the touchpad was a second way to open the system panel; there it is PS only.

### Checks run (host)

- `luxmips/src/test_luxpadmap.c`: both built-in layouts, map-file bounds and naming, and
  classification of virtual uinput devices shaped like a DualSense on each driver (controller,
  motion sensors, touchpad), a keyboard with a volume axis, a remote and an old joystick. PASS,
  also under AddressSanitizer.
- All eight users and the five sensor-skipping readers rebuild without new warnings; luxretro
  `fpu-check`, luxplay `check`, luxcast `test`, luxremote `test` (60/60) pass.
- luxretro's input code, luxcube and luxspd host builds, and luxpad's recording loop were driven
  with virtual controllers of both shapes: buttons, sticks, D-pad, PS and the touchpad click
  arrive as intended, the motion-sensor device is closed, and luxpad saves a map equal to the
  built-in layout of each driver.

Not checked: a real DualSense on the new driver. The codes come from
`drivers/hid/hid-playstation.c` in the tree.

## Installing (not done; needs someone at the projector)

Order matters: programs first, kernel second. The rebuilt programs work with both drivers; the
new kernel with the old programs does not (see above).

1. Deploy the rebuilt programs and `/etc/lux.d/53-hid.sh`; check the controller still works on
   the installed kernel (`hid-generic`).
2. Unpack `modules-hidps.tar.gz` over `/` and run `depmod 7.4.0-rc2-vf320-drm1`. Harmless on the
   installed kernel: the new `hid.ko` loads there, `hid-playstation.ko` does not.
3. On VFBOOT keep the running pair as the fallback (`vmlinux.uImage.prev` + `dtb_prev.bin`),
   copy the new `vmlinux.uImage` (the DTB stays), and boot it as a one-shot trial:
   `vf-boot linux --reboot`. It fails closed to HCRTOS; `vf-boot previous` returns to the old pair.
4. On the trial boot check: `uname -v` shows the new build date; Wi-Fi, sound, IR remote, HDMI
   input and the phone remote load as before; `cat /sys/class/input/event*/device/name` lists
   three DualSense devices; the menu, one game and luxvol react to the controller; `top` shows no
   program busy while the controller lies still (the motion sensors are not being read).
5. `vf-boot commit`.
