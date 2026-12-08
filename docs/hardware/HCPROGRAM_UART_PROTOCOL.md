# HCProgram UART flashing protocol (reverse-engineered 2026-06-26)

Recovered statically from `HCProgram_bridge.exe` (HiChip HC16xx / D3100). A
Python/Linux reimplementation over `/dev/ttyUSB0` (CH340) is **fully feasible**.

> **T10 strap is MANDATORY.** There is NO soft "reboot to download mode" command
> anywhere in the tool — it only ever talks to a chip already in mask-ROM (BROM)
> download mode, which is entered solely by the **T10-low power-on strap**. So this
> protocol does NOT avoid T10; the USB-stick dual-boot path does. Keep this for a
> Linux-native flasher (recovery / programmer-free flashing once T10 is strapped).

## Serial transport
- Open `/dev/ttyUSB0`, 8 data bits, ~8N1.
- **Baud 115200** for detect + DRAM-init; switch to **843750** (CH340 12 MHz/14)
  right AFTER the DRAM-init blob is EXEC'd.
- Detection = "open port, WRITE_MEM to DRAM at 115200, expect ACK `0x60`". No magic
  handshake byte.

## Wire commands (opcode → [sleep 2-5ms] → addr(4 LE, top byte |= 0x80) → … → ACK `0x60`)
| Opcode | Function | Frame |
|---|---|---|
| `0xEA` | WRITE MEM | addr[4], len[4], data[len], ACK |
| `0xEB` | READ MEM (dump/verify) | addr[4], len[4], <len bytes back>, ACK |
| `0xEC` | GO / jump-execute | addr[4], ACK |
| `0x50` ('P') | EXEC at address | addr[4], ACK |
| `0x4n`/`0x3n` | bridge-mode WRITE/READ | same framing, header byte differs (`0x40\|n`) |

Address top byte `|= 0x80` forces KSEG1 (uncached): host `0x800001F0` → sent `0xA00001F0`.
ACK polled up to 100× @ ~30ms.

## Four stages (GUI → wire)
1. **Init DRAM**: WRITE_MEM the ddrinit `.abs` to SRAM, EXEC it. Then switch to 843750 baud.
2. **Norflash config**: send NOR geometry (`TOTAL=0x2000000` ini but clamps to real 16MB,
   `ERASE=0x10000`, `SECTOR=0x10000`, `PAGE=0x100`).
3. **Download Updater**: WRITE_MEM updater to `0xA0000200`; write 16-byte handoff at
   `0xA00001F0` = `[fw_base, fw_size, 0xABCDABCD, 0xDEADDEAD]` (UART tag + sentinel;
   USB variant uses `0xEF12EF12`); EXEC `0x50` at `0xA0000200`.
4. **Write Flash**: the running updater programs NOR in 64KB segments (read-compare-skip),
   progress/status byte at register `0xB8818300` (0-100, `0xCC`/`0xDD`/`0xFF` = error).

## Blobs to ship (all present in-tree, verbatim)
- ddrinit: `hclinux/output/images/hc16xx_ddr3_128M_1066MHz.abs` (12288 B; magic `A5A55A5A`@0x10).
  Our board-stamped one = `images/bootloader/ddrinit_patched_2026-06-23.abs`.
- updater: `hclinux/output/images/hc16xx_jtag_updater.bin` (run @ `0xA0000200`, entry=byte0,
  first insns `lui a0,0xf1ff; ori a0,a0,0x7ff8`).
- firmware image: hcfota/uImage-packed, built by `build/tools/fdt/gen_flashbin.c`.

## Device-side contract
`components/applications/apps-b2bupdater/source/main.c` — updater reads the handoff words,
checks `0xABCDABCD`+`0xDEADDEAD`, writes status `0xAA` to `0xB8818300`, flashes.

## Python sketch
```python
def cmd(ser, op, addr, payload=b'', readlen=0, ack=True):
    a = addr | 0x80000000
    ser.write(bytes([op])); time.sleep(0.003)
    ser.write(struct.pack('<I', a))
    if op == 0xEA: ser.write(struct.pack('<I', len(payload)) + payload)
    if op == 0xEB: ser.write(struct.pack('<I', readlen)); data = ser.read(readlen)
    if ack: assert ser.read(1) == b'\x60'
# 1) write+EXEC ddrinit.abs @SRAM  2) baud->843750  3) norflash-cfg
# 4) write updater @0xA0000200  5) handoff[base,size,0xABCDABCD,0xDEADDEAD]@0x800001F0
# 6) EXEC(0x50) 0xA0000200  7) poll status @0xB8818300
```

Source refs: `HCProgram_bridge.exe` .text `0x410200-0x4112b0` (cmds), `0x40fed0` (handoff),
`0x40f4f0`/`0x40f900` (orchestrator/baud). Entry to BROM = T10 strap only.
