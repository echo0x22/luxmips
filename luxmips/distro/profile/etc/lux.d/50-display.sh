#!/bin/sh
# Register the board framebuffer after the network/SSH startup has been dispatched.
if [ ! -e /dev/fb0 ]; then
	modprobe hc16xx_fb || { echo "framebuffer module failed"; exit 1; }
fi
echo "framebuffer: $(cat /sys/class/graphics/fb0/virtual_size 2>/dev/null)"
