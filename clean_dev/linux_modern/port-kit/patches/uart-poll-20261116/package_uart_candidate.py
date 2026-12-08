#!/usr/bin/env python3
"""Finish a host-built uart1 release. No mount, target transport, or deployment."""
from pathlib import Path
import argparse
import difflib
import hashlib
import json
import os
import shutil
import struct
import subprocess
import sys
import tarfile

HERE = Path(__file__).resolve().parent
LM = HERE.parents[2]
ROOT = LM.parents[1]
KSRC = LM / 'worktrees/linux-audio-candidate'
BASE = LM / 'artifacts/linux-mainline-audio1-r3'
AUDIO = LM / 'audio-port'
TC = LM / 'toolchain-7x/bin'
RELEASE = '7.4.0-rc2-vf320-audio1-uart1'
BASE_MANIFEST = '2ef68d3165720a7e3f341e6f083fa7bc2882b6b6b1d91232d38d44aa49db84eb'
sys.path.insert(0, str(AUDIO))
from build_candidate import cpio_members


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(args, env=None):
    subprocess.run([str(a) for a in args], check=True, env=env)


def text(args):
    return subprocess.check_output([str(a) for a in args], text=True).strip()


def fdt_properties(path):
    data = path.read_bytes()
    magic, total, tree, strings, _, version, _, _, nstrings, ntree = struct.unpack('>10I', data[:40])
    assert magic == 0xd00dfeed and total == len(data) and version >= 17
    names = data[strings:strings+nstrings]
    stack, props, pos, end = [], {}, tree, tree+ntree
    while pos < end:
        token, = struct.unpack_from('>I', data, pos)
        pos += 4
        if token == 1:
            stop = data.index(0, pos, end)
            stack.append(data[pos:stop].decode())
            pos = (stop+4) & ~3
        elif token == 2:
            stack.pop()
        elif token == 3:
            size, nameoff = struct.unpack_from('>II', data, pos)
            pos += 8
            assert pos+size <= end and nameoff < len(names)
            name = names[nameoff:names.index(0, nameoff)].decode()
            key = ('/'+'/'.join(stack[1:]), name)
            assert key not in props
            props[key] = data[pos:pos+size]
            pos = (pos+size+3) & ~3
        elif token == 4:
            pass
        elif token == 9:
            assert not stack
            return props
        else:
            raise ValueError('invalid FDT token')
    raise ValueError('FDT missing END')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--staging', type=Path, default=LM/'artifacts/linux-mainline-audio1-uart1-r1.incomplete')
    parser.add_argument('--out', type=Path, default=LM/'artifacts/linux-mainline-audio1-uart1-r1')
    parser.add_argument('--probe', type=Path, required=True)
    parser.add_argument('--probe-sha256', required=True)
    args = parser.parse_args()
    staging, out, probe = args.staging.resolve(), args.out.resolve(), args.probe.resolve()
    assert not out.exists(), 'immutable destination already exists'
    assert staging.is_dir() and staging != out
    assert sha(BASE/'manifest.json') == BASE_MANIFEST
    assert len(args.probe_sha256) == 64 and sha(probe) == args.probe_sha256
    probe_manifest_path = probe.parent/'manifest.json'
    probe_manifest = json.loads(probe_manifest_path.read_text())
    assert probe_manifest['kernel_releases'] == ['7.4.0-rc2-vf320-audio1', RELEASE]
    probe_record = next(x for x in probe_manifest['files'] if x['bundle_path'] == 'vf-audio-probe')
    assert probe_record['sha256'] == args.probe_sha256
    assert probe_manifest['production_wire_control_enabled'] is False
    base = json.loads((BASE/'manifest.json').read_text())
    for name in ('config', 'board.dts', 'dtb.bin', 'vmlinux.uImage',
                 'initramfs-inputs/embedded.cpio'):
        assert sha(BASE/name) == base['sha256'][name], ('frozen input changed', name)
    manifest = json.loads((staging/'manifest.json').read_text())
    assert manifest['kernel_release'] == RELEASE
    assert (KSRC/'include/config/kernel.release').read_text().strip() == RELEASE
    assert manifest['source_head'] == base['source_head']
    assert manifest['wifi_module_included']
    assert sha(KSRC/'drivers/tty/serial/8250/8250_of.c') == 'a12f9f7e24fcb1f3f813a0db470789c84db31e36a604e0aecb2725ad18db98cd'
    expected_config = (BASE/'config').read_text().replace(
        'CONFIG_LOCALVERSION="-vf320-audio1"', 'CONFIG_LOCALVERSION="-vf320-audio1-uart1"')
    assert (staging/'config').read_text() == expected_config, 'unexpected configuration change'
    before, after = fdt_properties(BASE/'dtb.bin'), fdt_properties(staging/'dtb.bin')
    changed = {k for k in before.keys() | after.keys() if before.get(k) != after.get(k)}
    assert changed == {('/soc/serial@18818300', 'compatible')}, changed
    assert after[next(iter(changed))] == b'hichip,d3100-uart\x00ns16550a\x00'
    old_cpio = (BASE/'initramfs-inputs/embedded.cpio').read_bytes()
    new_cpio = (staging/'initramfs-inputs/embedded.cpio').read_bytes()
    assert cpio_members(old_cpio) == cpio_members(new_cpio), 'initramfs changed'
    for name in ('kernel/Makefile', 'kernel/vf320_pcm.c', 'kernel/audio_hw.c',
                 'include/vfaudio_hw.h', 'src/audio_hw.c'):
        assert sha(AUDIO/name) == base['audio_source_sha256'][name], name

    env = dict(os.environ, ARCH='mips', CROSS_COMPILE=str(TC/'mipsel-linux-'), LOCALVERSION='')
    env['PATH'] = str(TC)+os.pathsep+env.get('PATH', '')
    run(['make', '-C', KSRC, 'M='+str(AUDIO/'kernel'), '-j2', 'modules'], env)
    # Freeze only the two existing IR modules, excluding the new DDC target
    # now present in golden-port/kernel/Makefile. No new driver is included.
    ir = AUDIO/'build/uart1/ir'
    ir.mkdir(parents=True, exist_ok=True)
    for name in ('hc16xx-ir.c', 'hc16xx-ir-timing.h', 'rc-vf320.c'):
        shutil.copy2(LM/'golden-port/kernel'/name, ir/name)
    assert sha(ir/'hc16xx-ir.c') == 'aa904534012bf15420e0b6838baef05c122c8f2e0f6f73e3b9cf23f9bf35a71c'
    assert sha(ir/'rc-vf320.c') == '142231631b6fb45982440f5eb2e8f66bf656bcf2f56d7687ef567221291aa6ae'
    (ir/'Makefile').write_text('obj-m += hc16xx-ir.o rc-vf320.o\n')
    run(['make', '-C', KSRC, 'M='+str(ir), '-j2', 'modules'], env)
    rootfs = staging/'rootfs'
    mods = rootfs/'lib/modules'/RELEASE
    extra = mods/'extra'
    extra.mkdir(exist_ok=True)
    for source in (AUDIO/'kernel/snd-vf320.ko', ir/'hc16xx-ir.ko', ir/'rc-vf320.ko'):
        shutil.copy2(source, extra/source.name)
    tools = rootfs/'usr/local/bin'
    tools.mkdir(parents=True, exist_ok=True)
    shutil.copy2(probe, tools/'vf-audio-probe')
    (tools/'vf-audio-probe').chmod(0o755)
    run(['depmod', '-b', rootfs, RELEASE])
    paths = sorted(mods.rglob('*.ko'))
    oldmods = BASE/'rootfs/lib/modules'/base['kernel_release']
    assert {str(p.relative_to(mods)) for p in paths} == {
        str(p.relative_to(oldmods)) for p in oldmods.rglob('*.ko')}, 'module inventory expanded or lost'
    for path in paths:
        assert text(['modinfo', '-F', 'vermagic', path]).split()[0] == RELEASE, path
    symbols = {line.split()[1]: int(line.split()[0],16)
               for line in (staging/'Module.symvers').read_text().splitlines()}
    counts = {}
    for path in sorted(extra.glob('*.ko')):
        imports = text(['modprobe', '--dump-modversions', path]).splitlines()
        for line in imports:
            crc, symbol = line.split()
            assert symbols.get(symbol) == int(crc,16), (path.name, symbol)
        counts[path.stem] = len(imports)
    audit = {'kernel_release': RELEASE, 'all_imported_symbol_crcs_match': True,
             'all_module_vermagics_match': True, 'module_inventory_matches_audio1_r3': True,
             'import_counts': counts, 'module_count': len(paths)}
    (staging/'abi-audit.json').write_text(json.dumps(audit, indent=2)+'\n')
    repro = staging/'repro'
    repro.mkdir(exist_ok=True)
    for path in HERE.iterdir():
        if path.is_file():
            shutil.copy2(path, repro/path.name)
    shutil.copy2(probe_manifest_path, repro/'userspace-allowlist-manifest.json')
    (repro/'applied-kernel.patch').write_text(text(['git','-C',KSRC,'diff','--binary'])+'\n')
    (repro/'config.diff').write_text(''.join(difflib.unified_diff(
        (BASE/'config').read_text().splitlines(keepends=True),
        (staging/'config').read_text().splitlines(keepends=True),
        fromfile='audio1-r3/config', tofile='audio1-uart1/config')))
    for prefix, folder in [('audio', AUDIO), ('ir', ir)]:
        source_names = ('kernel/Makefile','kernel/vf320_pcm.c','kernel/audio_hw.c',
                        'include/vfaudio_hw.h','src/audio_hw.c') if prefix == 'audio' else (
                        'Makefile','hc16xx-ir.c','hc16xx-ir-timing.h','rc-vf320.c')
        for name in source_names:
            dest = repro/'external-source'/prefix/name
            dest.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(folder/name, dest)
    with tarfile.open(staging/'modules-uart1.tar.gz', 'w:gz') as archive:
        archive.add(mods, arcname='lib/modules/'+RELEASE)
        archive.add(tools/'vf-audio-probe', arcname='usr/local/bin/vf-audio-probe')
    manifest['abi_audit'] = audit
    manifest['audio'] = dict(base['audio'], hardware_validated=False, module_count=len(paths))
    manifest['console1_preserved'] = dict(base['console1_preserved'])
    manifest['uart_poll'] = {
        'physical_uart': '0x18818300', 'irq': 0, 'uart1_unchanged': True,
        'hardware_validated': False, 'autoload_config_added': False,
        'frozen_base_manifest_sha256': BASE_MANIFEST,
        'only_dtb_property_changed': '/soc/serial@18818300:compatible',
        'initramfs_members_unchanged': True,
        'initramfs_archive_byte_identical': old_cpio == new_cpio,
        'probe_sha256': sha(tools/'vf-audio-probe'),
        'probe_source_artifact': str(probe),
        'userspace_release_gate': 'probe must allow exact old audio1 and new audio1-uart1; companion addon separate',
        'ir_modules': 'existing optional IR drivers rebuilt from reviewed source snapshot; no IR DT activation',
        'live_prior_evidence': 'root TCXONC drained queued57 TX88->145 and FTDI captured marker bytes on audio1',
    }
    manifest['repro_source_sha256'] = {
        str(p.relative_to(repro)):sha(p) for p in sorted(repro.rglob('*')) if p.is_file()}
    manifest['sha256'] = {str(p.relative_to(staging)):sha(p) for p in sorted(staging.rglob('*'))
                          if p.is_file() and not p.is_symlink() and p.name not in ('manifest.json','SHA256SUMS')}
    (staging/'manifest.json').write_text(json.dumps(manifest, indent=2)+'\n')
    sums = dict(manifest['sha256'], **{'manifest.json':sha(staging/'manifest.json')})
    (staging/'SHA256SUMS').write_text(''.join(f'{h}  {name}\n' for name,h in sorted(sums.items())))
    # Immutable name is published only after all checks and receipts succeed.
    staging.rename(out)
    print(json.dumps({'out':str(out), 'kernel_release':RELEASE, 'modules':len(paths),
                      'manifest_sha256':sha(out/'manifest.json'),
                      'uimage_sha256':sha(out/'vmlinux.uImage'), 'dtb_sha256':sha(out/'dtb.bin')}))


if __name__ == '__main__':
    main()
