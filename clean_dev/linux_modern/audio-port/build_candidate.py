#!/usr/bin/env python3
"""Build/package only on the host. Never mounts, deploys or contacts the board."""
from pathlib import Path
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import tarfile

HERE=Path(__file__).resolve().parent
LM=HERE.parent
ROOT=LM.parents[1]
BASE=LM/'artifacts/linux-mainline-23c62304-console1'
KSRC=LM/'worktrees/linux-audio-candidate'
WIFI=HERE/'build/rtl8733bu-audio1'
TC=LM/'toolchains/current/bin'

def run(args,env=None):
    subprocess.run([str(x) for x in args],check=True,env=env)
def sha(p):return hashlib.sha256(p.read_bytes()).hexdigest()
def cpio_members(data):
    result={};pos=0
    while pos+110<=len(data):
        assert data[pos:pos+6]==b'070701'
        fields=[int(data[pos+6+8*i:pos+14+8*i],16) for i in range(13)]
        name=data[pos+110:pos+110+fields[11]-1].decode()
        start=(pos+110+fields[11]+3)&~3
        payload=data[start:start+fields[6]]
        # Generated directory/device timestamps vary with build time; preserve
        # every other metadata field, file content and link target exactly.
        fields[5]=0
        result[name]=(fields,payload)
        if name=='TRAILER!!!':return result
        pos=(start+len(payload)+3)&~3
    raise ValueError('truncated initramfs')
def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--out',type=Path,default=LM/'artifacts/linux-mainline-audio1')
    args=p.parse_args();out=args.out.resolve()
    if (out/'manifest.json').exists():raise SystemExit('Completed artifact already exists; choose a new --out.')
    if not WIFI.exists():shutil.copytree(LM/'worktrees/rtl8733bu-mainline',WIFI)
    if subprocess.check_output(['git','-C',str(KSRC),'rev-parse','HEAD'],text=True).strip()!='8ca22b6e7376662fed72d038df109a34b5ec0b3c':
        raise SystemExit('Unexpected kernel base')
    # Exact console1 source, memory/reserved regions/bootargs, plus one audio node.
    dts=HERE/'build/board-audio1.dts'
    dts.write_text((BASE/'board.dts').read_text()+'\n'+(HERE/'kernel/vf320-audio.dtsi').read_text()+'\n&vf_audio { status = "okay"; };\n')
    assert 'mem=71M' in dts.read_text()
    # Preserve every member's bytes, ownership, permissions and link target.
    old_cpio=(BASE/'initramfs-inputs/embedded.cpio').read_bytes()
    env=dict(os.environ,ARCH='mips',CROSS_COMPILE=str(TC/'mipsel-linux-'),LOCALVERSION='',
             KSRC=str(KSRC),TC_BIN=str(TC),DTS=str(dts),WIFI_SRC=str(WIFI),OUT=str(out),JOBS='2',
             TEMPLATE=str(BASE/'vmlinux.uImage'))
    env.pop('KBUILD_BUILD_TIMESTAMP',None)
    run([LM/'port-kit/build-mainline.sh'],env)
    run(['make','-C',KSRC,'M='+str(HERE/'kernel'),'-j2','modules'],env)
    run(['make','-C',HERE,'OUT=build/mips','CC='+str(TC/'mipsel-linux-gcc'),
         'AR='+str(TC/'mipsel-linux-ar'),'CFLAGS=-Os -g -std=c11 -Wall -Wextra -Werror -mips32r2 -mabi=32',
         'LDFLAGS=-static','-j2','all'],env)
    run(['qemu-mipsel',HERE/'build/mips/vf-audio-probe','--selftest'])
    new_cpio=(out/'initramfs-inputs/embedded.cpio').read_bytes()
    assert cpio_members(new_cpio)==cpio_members(old_cpio), 'initramfs members differ from console1'
    release=(KSRC/'include/config/kernel.release').read_text().strip()
    dest=out/'rootfs/lib/modules'/release/'extra'
    dest.mkdir(parents=True,exist_ok=True)
    shutil.copy2(HERE/'kernel/snd-vf320.ko',dest)
    for name in ('hc16xx-ir.ko','rc-vf320.ko'):
        src=LM/'golden-port/kernel'/name
        if src.exists():
            vermagic=subprocess.check_output(['modinfo','-F','vermagic',str(src)],text=True).split()[0]
            if vermagic==release:shutil.copy2(src,dest)
    tools=out/'rootfs/usr/local/bin';tools.mkdir(parents=True,exist_ok=True)
    shutil.copy2(HERE/'build/mips/vf-audio-probe',tools)
    run(['depmod','-b',out/'rootfs',release])
    modpaths=list((out/'rootfs/lib/modules'/release).rglob('*.ko'))
    for path in modpaths:
        assert subprocess.check_output(['modinfo','-F','vermagic',str(path)],text=True).split()[0]==release,str(path)
    symbols={words[1]:int(words[0],16) for line in (out/'Module.symvers').read_text().splitlines()
             if len(words:=line.split())>=2}
    counts={}
    for path in dest.glob('*.ko'):
        imports=subprocess.check_output(['modprobe','--dump-modversions',str(path)],text=True)
        for line in imports.splitlines():
            crc,symbol=line.split()
            assert symbols.get(symbol)==int(crc,16),(path.name,symbol,crc)
        counts[path.stem]=len(imports.splitlines())
    audit={'kernel_release':release,'all_imported_symbol_crcs_match':True,'import_counts':counts}
    (out/'abi-audit.json').write_text(json.dumps(audit,indent=2)+'\n')
    with tarfile.open(out/'modules-audio1.tar.gz','w:gz') as tar:
        tar.add(out/'rootfs/lib/modules'/release,arcname='lib/modules/'+release)
        tar.add(tools/'vf-audio-probe',arcname='usr/local/bin/vf-audio-probe')
    manifest=json.loads((out/'manifest.json').read_text())
    manifest['abi_audit']=audit
    manifest['audio']={'driver':'snd-vf320','hardware_validated':False,'module_count':len(modpaths),
        'default_muted':True,'peak_limit':128,'format':'48000/S16_LE/2','ring_bytes':4096,
        'period_frames':256,'copy_alignment_bytes':32,'progress':'real DMA cursor, 1ms poll, 10ms failure deadline',
        'autoload_config_added':False,'companion_control':'separate vfcompanion library; no automatic unmute'}
    manifest['console1_preserved']={'head':manifest['source_head'],'base_dts_sha256':sha(BASE/'board.dts'),
        'initramfs_members_identical_except_timestamps':True,'initramfs_archive_byte_identical':new_cpio==old_cpio,
        'memory_bootarg':'mem=71M','console_palette_patch':True,'console_flip_y_patch':True}
    manifest['audio_source_sha256']={str(x.relative_to(HERE)):sha(x) for directory in ('include','src','kernel','tests')
        for x in (HERE/directory).rglob('*') if x.is_file() and (x.suffix in ('.c','.h','.py','.dtsi') or x.name=='Makefile')
        and not x.name.endswith('.mod.c')}
    manifest['sha256']={str(x.relative_to(out)):sha(x) for x in out.rglob('*') if x.is_file() and not x.is_symlink()
        and x.name not in ('manifest.json','SHA256SUMS')}
    (out/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
    sums=dict(manifest['sha256']);sums['manifest.json']=sha(out/'manifest.json')
    (out/'SHA256SUMS').write_text(''.join(f'{digest}  {name}\n' for name,digest in sorted(sums.items())))
    print(json.dumps({'out':str(out),'release':release,'modules':len(modpaths),'hardware_validated':False}))
if __name__=='__main__':main()
