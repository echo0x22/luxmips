# SCPU (second CPU) probe — 2026-11-16

Goal of the first phase of the one-OS plan (our own drivers instead of the vendor firmware): run our own code on the
D3100's slave CPU (datasheet: 32-bit RISC, ≤600 MHz, 16K/16K caches) from mainline Linux.

## Start recipe (vendor source, not guessed)

`SDK-rtos/components/kernel/source/arch/mips/mips32r1/boot.S` — the AVP image's `_start`
is first *called on the main CPU* by the loader (`do_bootm_standalone`) and acts as launcher:

1. `EBase & 3` (CP0 $15 sel 1) tells the CPUs apart: 0 = SCPU (runs the real init),
   non-zero = main 74Kc (runs the launcher).
2. Launcher writes four instructions into SYS `0xb8800280..0x28c`
   (`lui t0,hi` / `ori t0,t0,lo` / `jr t0` / `nop`, target = `_start | 0xa0000000`),
   sets `0xb8800220` bit 1, waits 10 ms, expects the SCPU to write `2` to `0xb880006b`,
   otherwise clears bit 1, waits 10 ms and sets it again.
3. SYS `0x580` holds `0x1000ffff` (`b .`) on the live device — it looks like the SCPU's
   exception parking slot in the same register-backed boot space (inference).

Other facts: SCPU clock gate = `HC16_CPU1_CLK`, bit 31 of `0xb8800064` (0 = running, and it is 0);
SCPU clock select = `0xb880009c` bits 10:8, digital PLL field in `0xb88003b0[31:16]`;
the factory DT has `scpu { clock = <7>; scpu-dig-pll-clk = <0x320>; }` but the factory
firmware only ever does `0xb8800220 |= 0x01000000` — it does not seem to start the SCPU.

## Result (2026-11-16 evening): our code runs on the SCPU, started from Linux

```
magic=VCPU prid=0x00019655 ebase=0x80000000 config=0x80870180 config1=0x00D96C9E
status=0x04500004 cause=0x00008000   heartbeat 0x0006E836 -> 0x00373236 in 2.02 s   park ack=1
```
(`run9-full-probe-fresh-addr.log`). Decoded: PRId company 0x01 (MIPS), processor 0x96
(24KE family id), CPUNum 0, little-endian, MIPS32 with MIPS16e, no FPU, fixed-mapping MMU
(Config.MT=3), I-cache 16 KiB 2-way 16-byte lines, D-cache the same — matches the datasheet's
"slave CPU, 16K/16K". Status after reset: ERL=1, BEV=1.

What it took — every item below was measured on the device, in this order:

1. **A DDR instruction fetch through KSEG1 (uncached) hangs the core for good.** After one
   attempt the SCPU sits at PC `0xbfc00000` and ignores the reset bit until the SoC is rebooted.
   The very first test in the morning did exactly that, so every later negative result that
   boot (stub, clock matrix) was measured on an already-wedged core and is void.
2. Started from the bootloader instead (`launcher.S` packed as `avp.uImage` on VFBOOT — the
   loader calls it on the main CPU like the vendor AVP image, it performs the vendor steps and
   returns): the register-only stub runs, the loader sees the ack, and under Linux the stub keeps
   rewriting `0xb880006b` (write 0 or 7 → reads back 2).
3. With a healthy core Linux can stop and restart it with `0xb8800220` bit 1 as often as wanted.
4. `0xb88000a8` is a **live SCPU program-counter register** (reads `0xbfc00008/0c` in the stub
   loop, `0xb8800288` when looping through the SYS alias, `0x84f5xxxx` in RAM code).
   `0xb8800220` bit 4 reads 1 after the SCPU executed `wait`.
5. Uncached **data** access to DDR works (stub read `0xa4f40400`, wrote `0xa4f40404`).
6. Instruction fetch works from the boot registers, from the SYS-register alias
   (`jr 0xb8800288`), and from DDR **through KSEG0** (`jr 0x84f40000`) — not through KSEG1.
7. **The I-cache survives reset**: after loading a different program at the same address the
   core kept executing the previous one out of its cache (PC at the old loop). A program loaded
   at a fresh address runs. Real firmware therefore needs a small resident first stage at a
   fixed address that invalidates both caches and then jumps to the payload.

Recipe from Linux (see `scpu-run-keep.sh`): write code with `/dev/mem` (uncached) into RAM
the kernel does not own (used: phys `0x04f40000`/`0x04f50000`, above `mem=71M` and the
framebuffer), assert reset (`0x220` bit 1 = 0), write `lui t0,0x84f5 / ori t0,t0,0 / jr t0 / nop`
to `0xb8800280..28c`, release reset. Report tables must be written through KSEG1 or they stay
in the SCPU's D-cache.

State left on the device: `avp.uImage` (240 bytes, our launcher) stays on VFBOOT, so every
Linux boot starts the SCPU in the harmless register stub; currently the probe is parked in `wait`.

Open: why KSEG1 fetch from DDR hangs (vendor `boot.S` jumps to `_start | 0xa0000000`; not
reproduced here), SCPU clock source/frequency (select field is 0, never measured), interrupts,
SMBOX/mailbox, and whether the main-side `0xb8866000` block becomes readable.

## First attempt (morning) — superseded, kept for the record

Under Linux `7.4.0-rc2-vf320-audio1-uart1` (loader chime4096-r2):

| Test | Outcome |
|---|---|
| `probe.S` (heartbeat + CP0 dump) loaded at phys `0x07000000`, vector → `0xa7000000`, reset pulse | table stays zero (`run1.log`) |
| register-only stub (`lui t0,0xb880 / ori t1,zero,2 / b . / sb t1,0x6b(t0)`), both "set" and "pulse" | `0xb880006b` stays 0 (`regtest1.log`) |
| same stub × boot-ROM clock gate open/closed × clock select 0,1,2,3,7 | no life in any of 10 combinations (`regtest2.log`) |

Linux stayed healthy throughout. State left behind: `0xb8800220 = 0x01000000` (SCPU held in
reset; it was `0x01000002` after boot), vector registers, clock select and gates restored.
`0x18866000` (the SCPU-side SYSIO base in the vendor linker map) reads 0 from the main CPU.

8. **`wait` with interrupts off is fatal until reboot:** a parked probe (`wait` loop, IE=0) cannot be
   reset any more — `0x220` bit 1 is ignored, PC stays put. Reproduced twice.
9. Follow-up done the same day: `../vfrt/` — resident stage 0, C firmware with own vectors and timer
   interrupt, Linux loader. Measured SCPU clock: 594.0 MHz.

## Next

1. Resident stage 0: cache invalidate + jump through a pointer register.
2. `vfrt` skeleton in C: stack, exception vectors (EBase/BEV), timer interrupt, mailbox to Linux.
3. Measure the SCPU clock; try select 7 with the digital PLL (factory DT: 800 MHz).
4. A Linux-side loader (`vfrt-load`) instead of shell + devmem.
