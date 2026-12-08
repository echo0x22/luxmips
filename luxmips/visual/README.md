# LuxMIPS visual on the VF320

Physical device observations (2026-10-10): the stock display panel presents
raw 1280x720 BGRA framebuffer images upside-down **along Y only**. This is a
row-order issue, not a 180-degree rotation (left/right remain unchanged).
Generate the preview upright and export the device raw asset with
`Image.Transpose.FLIP_TOP_BOTTOM`; the source of truth is
`luxmips/tools/gen-splash.py`.

The VF320 linux kernel 7.2.9 `hc16xx_fb` module must include the
`hcfb_release` default-on/GMA retention fix (module srcversion
`38DBB1572B076FAAAC0953B`). Without it, the panel goes black as soon as
`luxfb` closes `/dev/fb0`, unless a process holds that descriptor open.
The working module was installed in `linux-modules-vf320 20261010.5`, and a
visible rendered image without a holder was confirmed on the projector.

The splash is a `1280x720x4` raw BGRA8888 image, gzip-compressed to ~55 KB.
The target's `luxfb` binary opens `/dev/fb0`, mmaps the device and copies
rows, then closes normally. No web server, Python, X11, compositor, or extra
font binaries are needed on-device.

`luxmips-visual 20261010.7` owns exactly:

- `/usr/local/bin/luxfb`
- `/usr/share/luxmips/splash.bgra.gz` (Y-inverted resource)
- `/etc/lux.d/55-splash.sh`

Do not have this package own `/etc/lux.d/50-display.sh`. That file is owned
by `luxmips-core`, and the earlier `luxmips-visual 20261010.6` overlaid it.
On the current device the original is backed up at
`/var/lib/prism/rollback/20261010-visual/50-display.before.sh` (SHA256
`ca1d6f0199a1e179390596e5f0d6ddd4b501d8999ec8671eb7a1b6a120bf86d3`).
After upgrading .6 to .7, restore the original core script from that backup
and run both `prism verify luxmips-core` and `prism verify luxmips-visual`.

Reference hashes:

- `.7` package: `1befdb6d163fbdc97f2471759e99cf941126c850ab4f2823eb4f08a292eb3f35`
- compressed Y-corrected image: `ceaa7e4844cbec9252603d6fcf1c019778c6b7b5591814259f74f8aa27d546fa`
- source framebuffer utility: `3e2f2678b67f977d41011a59046606c4f02d52aeb411043338776ca3e20c6584`

Host-only rebuild reference:

```sh
python3 luxmips/tools/gen-splash.py \
  --raw scratchpad/usb-release-20261010/diag/luxmips-splash-flipy.bgra \
  --preview images/bootloader/luxmips-splash-preview-20261010.png
gzip -9 -n -c scratchpad/usb-release-20261010/diag/luxmips-splash-flipy.bgra > \
  scratchpad/usb-release-20261010/diag/luxmips-splash-flipy.bgra.gz
```

Then stage the three files in a payload and run `prism-build` with name
`luxmips-visual` and a higher version than currently installed. Re-index the
repository using `luxmips/prism/host/prism-index`. Device boot is controlled
independently by `vf320.boot=trial` and the `vf320.trial` marker on VFBOOT:
**do not remove the marker unintentionally**; absent marker leads back to
HCRTOS on next reboot unless the user deliberately rearms the trial.
