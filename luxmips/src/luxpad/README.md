# luxpad — controller setup

Shows a drawing of the controller with the next control pulsing in amber and a one-line
instruction in the system language (`mkassets.py` renders the drawing and the English lines into
`luxpad.dat`, installed as `/usr/share/luxmips/luxpad.dat`, and the lines of every other LuxMenu
language from `lang/<code>.lang` into packs `luxpad-lang/<code>.lpt`, installed in
`/usr/share/luxmips/luxpad-lang/`; luxpad reads the language through `../luxi18n.h`, so the catalogs
go to `/usr/share/luxmips/lang/luxpad/`; `make install DESTDIR=...`); whatever is pressed is
recorded, so the person never needs to know console button names. Result: `/var/lib/luxmips/pad-VVVV-PPPP.map`, lines
`name key|abs code sign`, read by the menu and the games through `../luxpadmap.h`; for a
controller on another driver than hid-generic the file is `pad-VVVV-PPPP.<driver>.map`.
Integer-only drawing (the 74Kc has no FPU).
Remote BACK leaves.

DualSense over USB with hid-generic (measured): square 0x130, cross 0x131, circle 0x132, triangle
0x133, L1 0x134, R1 0x135, L2 0x136, R2 0x137, create 0x138, options 0x139, PS 0x13c, touchpad
0x13d; left stick ABS_X/ABS_Y (up = negative), right stick ABS_Z/ABS_RZ, triggers ABS_RX/ABS_RY,
D-pad ABS_HAT0X/HAT0Y. Before an axis step accepts a push, the stick recorded last has to come back
near its centre; without that wait the left stick's return was recorded as the right stick.

On hid-playstation the controller reports the evdev gamepad codes (`BTN_SOUTH`.., right stick
ABS_RX/ABS_RY, triggers ABS_Z/ABS_RZ; the built-in layout in `../luxpadmap.h`) and its touchpad
click arrives from a separate "Touchpad" device: luxpad skips that step there and the games read
the click from that device (legend while held in luxcube and luxspd; in luxdoom and luxanti only PS
opens the panel). A trigger is recognised by its rest position (the low end of its range), a D-pad
by its hat axes ABS_HAT0X/HAT0Y.
