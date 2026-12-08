#!/usr/bin/env python3
"""Host-only instruction trace of fixed vendor callbacks; never accesses hardware.

Uses the frozen quiet2 ELF and emulates RAM/MMIO in Unicorn. Operating-system
calls are explicit stubs recorded in the result. Unknown calls fail the trace.
This is control-flow/register evidence, not a hardware/ALSA validation.
"""
from pathlib import Path
import argparse
import hashlib
import json
import re
import struct
import subprocess
from elftools.elf.elffile import ELFFile
from unicorn import Uc, UC_ARCH_MIPS, UC_MODE_MIPS32, UC_MODE_LITTLE_ENDIAN, UC_HOOK_CODE, UC_HOOK_MEM_WRITE
from unicorn.mips_const import UC_MIPS_REG_A0, UC_MIPS_REG_A1, UC_MIPS_REG_A2, UC_MIPS_REG_A3, UC_MIPS_REG_SP, UC_MIPS_REG_RA, UC_MIPS_REG_PC, UC_MIPS_REG_V0

ROOT = Path(__file__).resolve().parents[3]
ELF = ROOT/'scratchpad/boot-uart-sound-20261115/hcrtos-audio-quiet2/artifacts/projector.out'
LIB = ROOT/'SDK-rtos/components/prebuilts/sysroot/usr/lib/libauddrv.a'
OBJDUMP = '/opt/mips32-mti-elf/2019.09-03-2/bin/mips-mti-elf-objdump'
FUNCTIONS = ['apll_dai_hw_params','i2s_dai_hw_params','spo_dai_hw_params',
             'i2so_platform_hw_params','spo_platform_hw_params','audio_unmute',
             'i2so_platform_trigger','spo_platform_trigger','spo_dai_trigger',
             'i2so_platform_set_volume','i2so_platform_gpio_mute.isra.1',
             'i2so_platform_transfer','i2so_data_copy','i2so_platform_delay']


def phys(a):
    return a & 0x1fffffff


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--output',type=Path,required=True)
    parser.add_argument('--fill',type=lambda v:int(v,0)&0xffffffff,default=0)
    args=parser.parse_args()
    with ELF.open('rb') as f:
        elf=ELFFile(f)
        syms={s.name:(int(s['st_value']) & 0xffffffff,int(s['st_size'])) for s in elf.get_section_by_name('.symtab').iter_symbols() if s.name}
        segments=[(int(s['p_vaddr']),s.data()) for s in elf.iter_segments() if s['p_type']=='PT_LOAD']
    asm=subprocess.check_output([OBJDUMP,'-dr',*[v for n in FUNCTIONS for v in ('-j','.text.'+n)],str(LIB)],text=True)
    names={}
    for m in re.finditer(r'Disassembly of section \.text\.([^:]+):\s+\w+ <([^>]+)>:',asm):
        names[m[1]]=m[2]
    table=subprocess.check_output([OBJDUMP,'-t',str(LIB)],text=True)
    for section in ['apll_dai','i2so_dai','spo_dai','i2so_platform','spo_platform']:
        match=re.search(r'^[0-9a-f]+\s+\w+\s+O\s+\.data\.'+section+r'\s+[0-9a-f]+\s+(.+)$',table,re.M)
        if match:names[section]=match[1]
        elif section in syms:names[section]=section
        else:raise ValueError('object missing '+section)
    report={'elf_sha256':hashlib.sha256(ELF.read_bytes()).hexdigest(),
            'archive_sha256':hashlib.sha256(LIB.read_bytes()).hexdigest(),
            'kind':'host instruction emulation; synthetic MMIO; no device access',
            'initial_mmio_fill':args.fill,'calls':[],'stubs':[],'writes':[],
            'params':{'rate':48000,'format':'S16_LE','channels':2,'period_frames':256,'periods':4,'source':0,'align':0,'sync':0}}
    u=Uc(UC_ARCH_MIPS,UC_MODE_MIPS32|UC_MODE_LITTLE_ENDIAN)
    u.mem_map(0,0x8000000)
    u.mem_map(0x18800000,0x20000)
    for addr,data in segments:u.mem_write(phys(addr),data)
    u.mem_write(0x18800000,struct.pack('<I',args.fill)* (0x20000//4))
    # Synthetic non-HC1512 ID selects the D3100 path; this is not a device read.
    u.mem_write(0x18800002,struct.pack('<H',0x1600))
    # DMA-ready/core-reset behavior is NOT simulated; registers are plain memory.
    active=[]
    recent=[]
    allowed=[(syms[names[n]][0],syms[names[n]][0]+syms[names[n]][1]) for n in FUNCTIONS]
    stub_names={'elog_output','__wrap_printf','printf','iprintf','puts','pinmux_select_setting','work_notifier_signal2',
                'vPortCacheFlush','vTaskEnterCritical','vTaskExitCritical',
                'audio_drc_init','dsp_eq_init','dsp_pbe_init','audio_twotone_init',
                'audio_lrbalance_init','audio_eq6_init','memalign','memcpy','memset',
                '__wrap_memcpy','__wrap_memset','gpio_set_output',
                'dsp_eq_process','dsp_pbe_process'}
    original={syms[n][0]:n for n in sorted(stub_names) if n in syms}
    stubs={}
    for i,(addr,name) in enumerate(original.items()):
        # Use a separate trampoline: several weak SDK functions are only8B.
        # Patching12B in-place would overwrite the next function. A NOP before
        # jr also isolates Unicorn hook register writes from branch bookkeeping.
        tramp=0x86300000+i*16
        u.mem_write(phys(addr),struct.pack('<2I',0x08000000|((tramp>>2)&0x3ffffff),0))
        u.mem_write(phys(tramp),struct.pack('<3I',0,0x03e00008,0))
        stubs[tramp]=name
    def code(uc,addr,size,_):
        recent.append((addr,uc.reg_read(UC_MIPS_REG_RA)))
        if len(recent)>12:recent.pop(0)
        if any(lo<=addr<hi for lo,hi in allowed):return
        if addr in original or addr-4 in original:return
        if addr-4 in stubs or addr-8 in stubs:return # return + delay slot
        if addr not in stubs:raise RuntimeError(f'unapproved execution {addr:08x}; recent={recent}')
        name=stubs[addr]
        av=[uc.reg_read(r) for r in (UC_MIPS_REG_A0,UC_MIPS_REG_A1,UC_MIPS_REG_A2,UC_MIPS_REG_A3)]
        report['stubs'].append({'phase':active[0],'name':name,'args':av})
        result=0
        if name=='memalign':
            assert av[0]==32 and av[1]<=65536
            result=0x86200000
        elif name in ('memset','__wrap_memset'):
            assert av[2]<=65536
            uc.mem_write(phys(av[0]),bytes([av[1]&255])*av[2]);result=av[0]
        elif name in ('memcpy','__wrap_memcpy'):
            assert av[2]<=65536
            uc.mem_write(phys(av[0]),bytes(uc.mem_read(phys(av[1]),av[2])));result=av[0]
        uc.reg_write(UC_MIPS_REG_V0,result)
    def write(uc,kind,addr,size,value,_):
        a=phys(addr)
        if 0x18800000<=a<0x18820000:
            report['writes'].append({'phase':active[0],'pc':uc.reg_read(UC_MIPS_REG_PC),
                                     'address':a,'width':size,'value':value&((1<<(size*8))-1)})
    u.hook_add(UC_HOOK_CODE,code)
    # Unicorn's MIPS memory hooks use physical addresses after KSEG translation.
    # Hook only MMIO, avoiding stack stores in branch delay slots.
    u.hook_add(UC_HOOK_MEM_WRITE,write,begin=0x18800000,end=0x1881ffff)
    p=bytearray(56)
    struct.pack_into('<4I',p,0,0,2,0,48000)
    # avsync.h enum AVSYNC_TYPE_FREERUN starts at0; mode2 adds STC headers.
    p[16:20]=bytes([0,0,2,16])
    struct.pack_into('<H',p,20,2)
    struct.pack_into('<2I',p,32,256,4)
    u.mem_write(0x6100000,bytes(p))
    # Vendor volume100 maps to target255. No physical gain law is assumed.
    u.mem_write(0x6100100,b'\x64')
    def call(name,object_name,second=0x86100000):
        addr=syms[names[name]][0]
        obj=syms[names[object_name]][0]
        active[:]=[name]
        u.reg_write(UC_MIPS_REG_A0,obj)
        u.reg_write(UC_MIPS_REG_A1,second)
        u.reg_write(UC_MIPS_REG_SP,0x860ff000)
        u.reg_write(UC_MIPS_REG_RA,0x86001000)
        try:
            u.emu_start(addr,0x86001000,count=100000)
        except Exception as exc:
            raise RuntimeError(f'{name}: {exc}; recent={recent[-12:]}') from exc
        if u.reg_read(UC_MIPS_REG_PC)!=0x86001000:raise RuntimeError('instruction budget exceeded')
        result=u.reg_read(UC_MIPS_REG_V0)
        report['calls'].append({'function':name,'address':addr,'object':obj,'result':result})
        if result:raise RuntimeError(f'{name} returned {result:x}')
    # Mirrors the API order in quiet2: SPO params first, then I2SO.
    call('spo_platform_hw_params','spo_platform')
    call('apll_dai_hw_params','apll_dai')
    call('spo_dai_hw_params','spo_dai')
    call('i2so_platform_hw_params','i2so_platform')
    call('i2s_dai_hw_params','i2so_dai')
    call('i2so_platform_set_volume','i2so_platform',0x86100100)
    call('spo_platform_trigger','spo_platform',0)
    call('spo_dai_trigger','spo_dai',0)
    call('i2so_platform_trigger','i2so_platform',0)
    u.mem_write(0x6100200,struct.pack('<3I',0x86101000,256,0))
    u.mem_write(0x6101000,b'\0'*1024)
    for _ in range(3):call('i2so_platform_transfer','i2so_platform',0x86100200)
    call('i2so_platform_trigger','i2so_platform',1)
    call('spo_dai_trigger','spo_dai',1)
    args.output.write_text(json.dumps(report,indent=2)+'\n')
    print(json.dumps({'output':str(args.output),'calls':len(report['calls']),'MMIO_writes':len(report['writes']),'stubs':len(report['stubs'])}))

if __name__=='__main__':main()
