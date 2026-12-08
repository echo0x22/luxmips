#!/usr/bin/env python3
"""Emu variant for the HDMI RX driver.

Unicorn loses the branch target when a UC_HOOK_MEM_* callback fires for a load/store in a
branch delay slot (`jr ra; sb zero,0(a1)` -> pc=0). The HDMI RX HAL is full of such tails, so
MMIO is traced here with a CODE hook that decodes every load/store before it executes:
stores are logged (value taken from rt), loads get their value poked into the backing RAM
first (read callbacks), so the instruction itself then reads it.
"""
import struct, sys
from pathlib import Path
ROOT = Path(__file__).resolve().parents[4]
DE = str(ROOT / 'scratchpad/re-20261116/de')
sys.path.insert(0, DE)
from unicorn import *
from unicorn.mips_const import *
import emu as _emu

_orig_hook_add = Uc.hook_add


def _hook_add(self, htype, cb, user_data=None, begin=1, end=0, *a):
    if htype in (UC_HOOK_MEM_WRITE, UC_HOOK_MEM_READ) and begin == 0x18800000:
        return 0
    return _orig_hook_add(self, htype, cb, user_data, begin, end, *a)


Uc.hook_add = _hook_add

LD = {0x20: (1, 's'), 0x21: (2, 's'), 0x23: (4, 'u'), 0x24: (1, 'u'), 0x25: (2, 'u'), 0x22: (4, 'l'), 0x26: (4, 'r')}
ST = {0x28: 1, 0x29: 2, 0x2b: 4, 0x2a: 4, 0x2e: 4}
GPR = [UC_MIPS_REG_0 + i for i in range(32)]


class Emu(_emu.Emu):
    def __init__(self, *a, **k):
        super().__init__(*a, **k)
        lo, hi = self.image
        self.uc.hook_add(UC_HOOK_CODE, self._ls_hook, begin=lo, end=hi)
        self.mmio_lo, self.mmio_hi = 0x18800000, 0x18900000

    def _ls_hook(self, uc, addr, size, ud):
        insn = struct.unpack('<I', uc.mem_read(_emu.P(addr), 4))[0]
        op = insn >> 26
        if op not in LD and op not in ST:
            return
        rs = (insn >> 21) & 31
        rt = (insn >> 16) & 31
        imm = insn & 0xffff
        if imm & 0x8000:
            imm -= 0x10000
        ea = (uc.reg_read(GPR[rs]) + imm) & 0xffffffff
        pa = _emu.P(ea)
        if not (self.mmio_lo <= pa < self.mmio_hi):
            return
        va = pa | 0xa0000000
        wa = va & ~3
        if op in ST:
            sz = ST[op]
            val = uc.reg_read(GPR[rt]) & ((1 << (8 * sz)) - 1)
            cur = self.mmio.get(wa, struct.unpack('<I', uc.mem_read(wa & 0x1fffffff, 4))[0])
            sh = (va & 3) * 8
            mask = ((1 << (8 * sz)) - 1) << sh
            new = ((cur & ~mask) | ((val << sh) & mask)) & 0xffffffff
            self.seq += 1
            self.mmio_log.append((self.seq, 'W', va, sz, val, addr, tuple(self.ctx())))
            if self.verbose:
                print('  W%d %08x <- %08x   (%s)' % (sz, va, val, self.where(addr)))
            self.mmio[wa] = new
            # the store itself updates RAM; mirror the merged word now so a write callback sees it
            uc.mem_write(wa & 0x1fffffff, struct.pack('<I', new))
            cb = self.mmio_write_cb.get(wa)
            if cb:
                cb(self, wa, new)
                uc.mem_write(wa & 0x1fffffff, struct.pack('<I', self.mmio.get(wa, new) & 0xffffffff))
        else:
            sz = LD[op][0]
            cur = self.mmio.get(wa, 0)
            cb = self.mmio_read_cb.get(wa)
            if cb:
                cur = cb(self, wa, cur) & 0xffffffff
            uc.mem_write(wa & 0x1fffffff, struct.pack('<I', cur))
            if self.log_reads:
                self.seq += 1
                v = (cur >> ((va & 3) * 8)) & ((1 << (8 * sz)) - 1)
                self.mmio_log.append((self.seq, 'R', va, sz, v, addr, tuple(self.ctx())))
                if self.verbose:
                    print('  R%d %08x -> %08x   (%s)' % (sz, va, v, self.where(addr)))
