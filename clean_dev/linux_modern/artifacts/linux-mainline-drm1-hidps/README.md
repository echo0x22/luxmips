# drm1 + hid-playstation candidate (2026-11-23)

Host-built only. **Nothing here has run on the projector.**

The installed `7.4.0-rc2-vf320-drm1` kernel with three more options: `CONFIG_HID_PLAYSTATION=m`,
`CONFIG_LEDS_CLASS_MULTICOLOR=m`, `CONFIG_POWER_SUPPLY=y` (`repro/config.diff`). Same release
string, same DTB, no exported symbol CRC changed, so the installed module tree stays valid
(`abi-audit.json`). Built in `worktrees/linux-drm-hidps` with `port-kit/build-mainline.sh`
(`JOBS=3`, DTS and uImage template as in `linux-mainline-drm1/repro/build_drm1.sh`, no WiFi source).

To install: `vmlinux.uImage` and `modules-hidps.tar.gz` (hid.ko, hid-playstation.ko,
led-class-multicolor.ko). Do not install the kernel without the programs rebuilt against
`luxmips/src/luxpadmap.h`. Reasons, checks and the install order:
`docs/linux/HID_PLAYSTATION_2026-11-23.md`.
