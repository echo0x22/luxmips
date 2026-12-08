# Recovery & troubleshooting

Ordered from quickest fix to bare-metal rescue. The projector has three boot targets: **LuxMIPS** from USB (normal), the **previous kernel** kept on the stick, and **Safe boot** (the firmware in SPI flash, independent of USB). Switch between them under **Settings → System → Start next time**.

| Symptom | Fix |
|---|---|
| **App froze or screen shows garbage** | For managed games, press **INPUT**, choose **Main**, and press **OK** (or hold **MENU** for Quick Settings). For unmanaged or frozen apps, hold **BACK** for 1 second to force-close the running app. If the menu itself is wedged, SSH in and run `luxmenu restart` (from Home only, never while a game or app owns the display). |
| **System USB stick bumped or unplugged** | With the stick guard active (`/dev/lux/*`), I/O pauses instead of failing. Plug the stick back in and wait a couple of seconds for the guard to reattach it (even if Linux re-numbers it as `sdb`). You can inspect it via `luxstick status`. |
| **Sound or picture looks wrong after an update** | Under **Settings → Sound → Enhanced sound**, switch between **Off**, **On**, and **Night** (stored in `/etc/luxaud.conf` as `dsp=0`, `1`, `2`). To revert the video plane to stock vendor scaler tables, write `vendor` to `/etc/luxmips/scaler` (remove the file to restore the sharper tables). |
| **Wi-Fi dropped after a heavy transfer** | Give `lux-netwatch` two minutes — it reloads the driver automatically (`/var/log/netwatch/`). If the log ends with `needs-reboot`, power-cycle the projector. |
| **Phone cannot find the projector** | Check both are on the same Wi-Fi and verify the IP in **Settings → Network**. On Android 8–12, grant Location permission to LuxLink (required by Android for Wi-Fi Direct). |
| **New kernel hangs on boot** | Power-cycle once. Failed `trial` boots never loop — the next boot drops straight into Safe boot. Then select the previous kernel on your laptop (`scripts/vf320_boot_select.sh --disk /dev/sdX previous`) or from Linux (`vf-boot previous --reboot`). |
| **Linux refuses to boot at all** | Unplug the USB stick: OmniBoot falls back to Safe boot in flash automatically. If your flash firmware slot runs LuxMIPS Safe Mode (R18 includes HDMI capture with HDMI audio as well as SSH/Wi-Fi), you can repair the stick's boot pair from `.prev` with `vf-boot repair-primary`, or rebuild the stick on your laptop ([INSTALL.md](INSTALL.md), step 3). |
| **You want Safe boot on purpose** | **Settings → System → Safe boot** (hold **OK** for 2 s), run `vf-boot hcrtos`, or simply unplug the USB stick. |
| **Staged loader update failed** | OmniBoot writes `vf320.fota.fail` on `VFBOOT` and continues booting; run `vf-boot fota-status` to inspect the code. Downgrades (same or older version) are refused before flash is touched. |
| **Completely dead, even without the USB stick** | The loader region in SPI NOR is damaged. Restore your 16 MiB backup with a CH341A programmer ([INSTALL.md](INSTALL.md), step 1). |

## Serial console

For low-level diagnosis, wire a 3.3 V USB-UART adapter to the debug pads and connect **only** via `scripts/vf320sh.py --uart` (plain serial terminals can assert DTR/RTS and halt the CPU — see [Safety](README.md#safety)). Capture a full boot log with:

```sh
scripts/vf320sh.py --uart --listen 30
```
