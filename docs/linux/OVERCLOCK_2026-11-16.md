# CPU clock above 1008 MHz — measured 2026-11-16 (new unit)

The main CPU runs from the SoC's digital PLL: `0xb8800380[31:16] = ((MHz*10-24)/24) | 0x8000`
(2.4 MHz steps), selected by `0xb8800074[10:8] = 7`. The kernel programs it at boot from the
device tree (`/cpus/cpu@0 mcpu-dig-pll-clk`, `arch/mips/hc16xx/init.c`) and takes the rate for
timekeeping from `/clocks/fdig clock-frequency`; both must change together:

```sh
fdtput -t u dtb.bin /cpus/cpu@0 mcpu-dig-pll-clk 1188
fdtput -t u dtb.bin /clocks/fdig clock-frequency 1188000000
```

Each step was a one-shot trial boot (`vf-boot linux`) of the drm1 kernel with only the DTB changed;
the previous pair on VFBOOT is the same kernel with the 1008 MHz DTB (`vf-boot previous` rolls back).
Only the CPU clock was touched (DDR, GE, AVP/SCPU clocks unchanged). No temperature sensor was read.

| CPU clock | boots | serial console | 720p JPEG decode | 540p decode | stress (4 passes, digests verified) |
|---|---|---|---|---|---|
| 1008 MHz (was default) | yes | ok | 43.1 ms | 23.9 ms | 183 s, 0 mismatches |
| 1104 | yes | ok | 41.1 | 22.4 | 174 s, 0 |
| 1188 (vendor's highest fixed tap) | yes | ok | 38.4 | 21.2 | 169 s, 0 |
| 1296 | yes | ok | 36.4 | 20.0 | 164 s, 0 |
| 1392 | yes | **broken**: repeats the last line forever, no login | not recorded | not recorded | 161 s, 0 |

Speed grows only about half as fast as the clock (+29 % clock at 1296 -> -16 % decode time): the
DDR does not get faster.

At 1392 MHz the kernel, Wi-Fi and SSH worked but ttyS0 did not, and `reboot` then hangs for ever
because init blocks writing to the console: leave it with `sync; reboot -f` over SSH. Treat 1392 as
past the limit; 1296 is only 7 % below it.

**Default since 2026-11-16 evening: 1188 MHz** (the vendor's own highest tap, 15 % under the first
failure). Soak before committing: 14 stress passes, 596 s, 0 mismatches, no kernel messages.
That is ten minutes, not days: if odd crashes or file corruption ever show up, go back first
(`vf-boot previous`, or put `/root/oc/dtb-1008.bin` back as `VFBOOT:/dtb.bin`).

End-to-end casting at 1188 MHz (60 fps source, picture only): 854x480 47 fps, 960x540 40,
1024x576 35.5, 1152x648 28, 1280x720 23.4 (at 1008: 42 / 34 / 30 / - / 21).

Benchmarks and stress script: `scratchpad/third_party/jbench3.c`, `port-kit/tools/cpu-stress.sh`;
DTB: `artifacts/linux-mainline-drm1/dtb-1188.bin`.
