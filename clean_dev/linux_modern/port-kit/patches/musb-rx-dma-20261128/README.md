# MUSB RX DMA stall fix (`musb-rx-dma-20261128`)

Root-cause analysis: `docs/linux/WIFI_HANG_2026-11-28.md`.

## Patches

1. **`0001-usb-musb-hc16xx-vendor-rx-dma-policy-and-pio-fallback.patch`** (primary fix)
   - `musbhsdma.c`:
     - Uses HiChip's burst modes: `INCR8` on RX, `UNSPEC` on TX (instead of `INCR16`).
     - Implements `dma_channel_is_compatible()` (and keeps the defense-in-depth check in `dma_channel_program()`) refusing RX DMA for `len < rx_min_dma_len || (len & 3)` or unaligned `buf` so short/unaligned RX packets fall back to PIO. Default `rx_min_dma_len = 512` (exact HiChip RTOS policy: keeps 512-byte USB stick reads on DMA while routing all short Wi-Fi packets — 405 B, 450 B, 452 B — to PIO).
     - Exposes `/sys/module/musb_hdrc/parameters/rx_min_dma_len` (0644) and boot cmdline `musb_hdrc.rx_min_dma_len=...`. Writing `65536` forces all Mode-0 RX to PIO at runtime for A/B testing without a kernel rebuild.
     - Logs `MUSB_HSDMA_BUSERROR` with `dev_err_ratelimited()`.
   - `musb_host.c`:
     - Checks `dma->is_compatible()` in `musb_rx_dma_in_inventra_cppi41()` **before** writing `DMAENAB | AUTOCLEAR` to `MUSB_RXCSR`, so declined packets never glitch `MUSB_RXCSR` or the RX FIFO; also preserves `MUSB_RXCSR_H_WZC_BITS` on the `!done` fallback path.
     - Vendor patch `0013`: sets `dma = NULL;` when `musb_rx_dma_in_inventra_cppi41()` returns `0`, so `musb_host_rx()` drains the packet via PIO instead of logging `"error: rx_dma failed"` and dropping it.
     - Vendor patches `0010` + `0017`: `MUSB_USB_DMA_ALIGN 8` and 24-byte padding in `struct musb_temp_buffer`.
   - `musb_core.c`:
     - Vendor patch `0008`: forces `musb->bulk_split = false`.

2. **`0002-usb-musb-hc16xx-regclk-and-clean-unbind.patch`** (secondary fix / recovery enabler)
   - `hc16xx.c`:
     - Guards `usb_put_phy()` in `hc16xx_musb_exit()` on `musb->xceiv->dev != NULL` so `musb-hdrc.3.auto` can be unbound/rebound cleanly to pulse SYS reset `0x18800084` bit 29 without oopsing.
     - Does **not** touch `0x1880007c` bits 12/13 (changing the USB register clock on Linux's clock tree in `rc1130` broke USB0 device 3 enumeration).

## Applying & trial-booting

Apply against either `clean_dev/linux_modern/worktrees/linux-mainline` or a fresh `rc1129` source tree:

```sh
patch -p1 < clean_dev/linux_modern/port-kit/patches/musb-rx-dma-20261128/0001-usb-musb-hc16xx-vendor-rx-dma-policy-and-pio-fallback.patch
patch -p1 < clean_dev/linux_modern/port-kit/patches/musb-rx-dma-20261128/0002-usb-musb-hc16xx-regclk-and-clean-unbind.patch
```
