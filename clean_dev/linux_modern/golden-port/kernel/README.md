# HC16xx kernel candidates

These external modules are separate from the primary Linux tree, configuration
and DT. They have **not been loaded on the projector**. No driver opens or changes
the host's UART or the board's console transport.

`hc16xx-ddc.ko` is the separate bounded HDMI EDID/DDC candidate, documented in
[../DDC.md](../DDC.md). It uses the same external-module build command below,
but does not depend on rc-core. Its DT fragment is also disabled; it has no
autoload/default EDID and no HPD/PHY/video implementation.

## Infrared receiver

`hc16xx-ir.c` ports the byte-register receiver interface from the canonical SDK's
`components/kernel/source/drivers/input/rc/hc_rc.c` and the older Linux overlay to the
current rc-core API. `rc-vf320.c` uses NEC address `0x01` and the key codes already
recorded by this project's earlier capture in SDK `rc-hcdemo.c`. This work has
not independently remeasured those codes.

The port keeps IRQ work bounded by the 127-entry reported FIFO count, returns
`IRQ_NONE` for unrelated interrupts, resets a truncated raw event sequence after
queue overflow, and synchronizes IRQ teardown before unregistering the receiver.
Open/close, timeout changes and suspend/resume serialize register access. Wake
from system suspend is not implemented. Platform pinctrl/clock routing must be
established separately; the driver does not invent board-wide register writes.
An early evdev open during probe returns `-EAGAIN` until the IRQ handler and its
cleanup action are installed, so registration cannot expose an unhandled IRQ.

The old timeout formula could underflow below one 1024-us quantum and truncated
requests downward. The new pure helper rounds up within 1024..262144 us, and the
initial hardware timeout is the same value exposed by rc-core. The exhaustive
native, ASan/UBSan and MIPS-QEMU test covers every accepted integer timeout and
all 256 FIFO pulse/space encodings. A default 125000-us request becomes 125952 us.

The disabled `ir-candidate.dtsi` records the known register base and the still
inferred SoC interrupt number. It is not sufficient by itself to enable the
receiver: the current minimal Linux DT has no pinctrl provider for the original
pin14/mux1. `ir.config` is a reference configuration fragment, never auto-applied.

## Reproducible compile check

On 2026-11-16 both modules compiled and passed modpost against the audio port's
isolated `linux-audio-candidate` at port HEAD `8ca22b6e7376`, release
`7.4.0-rc2-vf320-audio1`. The full candidate kernel supplies `Module.symvers` and
`CONFIG_RC_CORE=m`, `CONFIG_IR_NEC_DECODER=m`. From the repository root:

```sh
make -C clean_dev/linux_modern/worktrees/linux-audio-candidate \
  M="$PWD/clean_dev/linux_modern/golden-port/kernel" ARCH=mips \
  CROSS_COMPILE="$PWD/clean_dev/linux_modern/toolchains/current/bin/mipsel-linux-" \
  LOCALVERSION= -j2 modules
modinfo -F vermagic clean_dev/linux_modern/golden-port/kernel/hc16xx-ir.ko
```

The result is MIPS32r2/o32 little-endian `hc16xx-ir.ko` and `rc-vf320.ko`, with
`7.4.0-rc2-vf320-audio1 mod_unload modversions MIPS32_R2 32BIT` vermagic. This
proves build/API compatibility with that candidate, not pinmux, IRQ delivery,
remote decoding or wakeup on hardware. No install/autoload rule is provided.
