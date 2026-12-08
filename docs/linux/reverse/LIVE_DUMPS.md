# Live reference dumps (loader `dump1`, 2026-11-16)

For reversing the video plane and the H.264 decoder we need register and memory snapshots of a
state in which the vendor code is actually showing video. The bootloader is that state: it plays
H.264 status clips through the vendor decoder onto the video plane on every boot.

Installed loader `dump1` (HCFOTA `2611162200`, `images/releases/2026-11-16-boot-chime-amber/dump1/`,
= stickfota-r2 + this) serves a one-shot request from the stick while the "checking USB" clip
loops:

- `VFBOOT:/vf320.dump` — lines `<hex physical address> <hex length>` (max 24 MiB in total)
- `VFBOOT:/vf320.dump.out` — answer: records `"VFD1"`, u32 address, u32 length, data (read through
  KSEG1, i.e. what the hardware sees). Created before anything is read; while it exists the loader
  does nothing, so a range that hangs the bus cannot hang every later boot. Reads only.

Helper: `scratchpad/re-20261116/live/redump.py` — `loader_dump(ranges, tag)` (stage, reboot, fetch),
`linux_dump(ranges, tag)` (same ranges with devmem under Linux), `parse`, `diff`.

First result (graphics block `0x18808000` and SYS `0x18800000`, clip playing vs idle Linux): the
loader runs the CPU from clock select 4 with the PLL at 900 MHz; SYS `0x64`/`0x8c` (clock gates)
differ: `0x8c` = `f8009e7f` in the loader, `ffff9e7f` under Linux; `0x18808190` differs in bit 21,
`0x188081fc` is 1 in the loader and 0 under Linux. Files: `scratchpad/re-20261116/live/*.vfd`.
