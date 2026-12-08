#!/bin/sh
# USB keyboards, mice and game controllers (the USB-C port and the internal hub). The drm1 kernel
# has HID as modules. A DualSense or DualShock 4 gets hid-playstation where the kernel has it
# (the gamepad button codes every program expects, luxmips/src/luxpadmap.h); on a kernel without
# that module the modprobe fails quietly and the controller works through hid-generic as before.
# In the background: nothing waits for them (the menu notices new input devices itself).
(
	modprobe evdev 2>/dev/null
	modprobe hid 2>/dev/null
	modprobe hid-playstation 2>/dev/null	# before usbhid: it is there when the controller is probed
	modprobe usbhid 2>/dev/null
	modprobe hid-generic 2>/dev/null
) </dev/null >/dev/null 2>&1 &
exit 0
