# Initramfs of the VF320 kernel. Paths are relative to the kernel tree (kernel/), where an
# in-tree build runs gen_init_cpio. busybox is the static mipsel BusyBox built by build-busybox.sh.
dir     /dev      0755 0 0
nod     /dev/console 0600 0 0 c 5 1
nod     /dev/null    0666 0 0 c 1 3
nod     /dev/ttyS0   0600 0 0 c 4 64
dir     /proc     0755 0 0
dir     /sys      0755 0 0
dir     /tmp      0777 0 0
dir     /root     0700 0 0
dir     /bin      0755 0 0
file    /bin/busybox ../clean_dev/linux_modern/port-kit/initramfs/busybox 0755 0 0
file    /init        ../clean_dev/linux_modern/port-kit/initramfs/init    0755 0 0
slink   /bin/sh   /bin/busybox 0777 0 0
dir     /lib          0755 0 0
dir     /lib/firmware 0755 0 0
dir     /lib/firmware/rtlwifi 0755 0 0
dir     /lib/modules 0755 0 0
file    /lib/modules/dm-mod.ko ../clean_dev/linux_modern/port-kit/initramfs/stick/dm-mod.ko 0644 0 0
file    /lib/modules/dm-multipath.ko ../clean_dev/linux_modern/port-kit/initramfs/stick/dm-multipath.ko 0644 0 0
file    /lib/modules/dm-round-robin.ko ../clean_dev/linux_modern/port-kit/initramfs/stick/dm-round-robin.ko 0644 0 0
file    /bin/luxstick ../clean_dev/linux_modern/port-kit/initramfs/stick/luxstick 0755 0 0
