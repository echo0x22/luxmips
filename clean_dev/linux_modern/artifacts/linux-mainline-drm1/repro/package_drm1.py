#!/usr/bin/env python3
"""Finish the host-built drm1 candidate. No mount, target transport or deployment."""
from pathlib import Path
import argparse
import difflib
import hashlib
import json
import os
import shutil
import subprocess
import tarfile
import tempfile

HERE = Path(__file__).resolve().parent
PROJECT = HERE.parents[4]
LM = PROJECT / 'clean_dev/linux_modern'
KSRC = LM / 'worktrees/linux-drm'
BASE = LM / 'artifacts/linux-mainline-audio1-uart1-r1'
RELEASE = '7.4.0-rc2-vf320-drm1'
BASE_RELEASE = '7.4.0-rc2-vf320-audio1-uart1'
NEW_MODULES = {
    'kernel/drivers/gpu/drm/drm.ko',
    'kernel/drivers/gpu/drm/drm_kms_helper.ko',
    'kernel/drivers/gpu/drm/drm_shmem_helper.ko',
    'kernel/drivers/gpu/drm/clients/drm_client_lib.ko',
    'kernel/drivers/gpu/drm/drm_panel.ko',
    'kernel/drivers/gpu/drm/drm_panel_orientation_quirks.ko',
    'kernel/drivers/gpu/drm/tiny/hc16xx-drm.ko',
    'kernel/drivers/i2c/i2c-core.ko',
    'kernel/drivers/base/regmap/regmap-i2c.ko',
}


def sha(path):
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def text(args, **kw):
    return subprocess.check_output([str(a) for a in args], text=True, **kw).strip()


def cpio_members(data):
    members, pos = {}, 0
    while pos + 110 <= len(data):
        assert data[pos:pos + 6] == b'070701'
        f = [int(data[pos + 6 + 8 * i:pos + 14 + 8 * i], 16) for i in range(13)]
        size, namesize = f[6], f[11]
        name = data[pos + 110:pos + 110 + namesize - 1].decode()
        start = (pos + 110 + namesize + 3) & ~3
        if name == 'TRAILER!!!':
            break
        # mode, uid, gid, nlink, size, rdev major/minor, content (no mtime, no inode)
        members[name] = (f[1], f[2], f[3], f[4], f[6], f[9], f[10], data[start:start + size])
        pos = (start + size + 3) & ~3
    return members


def set_symbols(config):
    out = {}
    for line in config.splitlines():
        if line.startswith('CONFIG_') and '=' in line:
            key, value = line.split('=', 1)
            out[key] = value
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--staging', type=Path, required=True)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--ext', type=Path, required=True)
    ap.add_argument('--hostcheck', type=Path, required=True)
    args = ap.parse_args()
    staging, out, ext = args.staging.resolve(), args.out.resolve(), args.ext.resolve()
    assert staging.is_dir() and not out.exists()

    base = json.loads((BASE / 'manifest.json').read_text())
    manifest = json.loads((staging / 'manifest.json').read_text())
    assert manifest['kernel_release'] == RELEASE
    assert (KSRC / 'include/config/kernel.release').read_text().strip() == RELEASE
    assert manifest['source_head'] == base['source_head']
    assert manifest['wifi_module_included']
    assert manifest['compiler_version'] == base['compiler_version']
    assert manifest['template_sha256'] == base['template_sha256']

    # Inputs that must be identical to the running build.
    for name in ('config', 'board.dts', 'dtb.bin', 'Module.symvers', 'initramfs-inputs/embedded.cpio'):
        assert sha(BASE / name) == base['sha256'][name], ('frozen input changed', name)
    assert sha(staging / 'board.dts') == sha(BASE / 'board.dts')
    dtb_identical = (staging / 'dtb.bin').read_bytes() == (BASE / 'dtb.bin').read_bytes()
    assert dtb_identical, 'DTB differs from the running build'
    old_cpio = (BASE / 'initramfs-inputs/embedded.cpio').read_bytes()
    new_cpio = (staging / 'initramfs-inputs/embedded.cpio').read_bytes()
    assert cpio_members(old_cpio) == cpio_members(new_cpio), 'initramfs members changed'
    assert manifest['initramfs_inputs'] == base['initramfs_inputs']
    assert manifest['wifi_source_sha256'] == base['wifi_source_sha256'], 'WiFi source differs'
    for name in ('audio/kernel/Makefile', 'audio/kernel/vf320_pcm.c', 'audio/kernel/audio_hw.c',
                 'audio/include/vfaudio_hw.h', 'audio/src/audio_hw.c', 'ir/Makefile',
                 'ir/hc16xx-ir.c', 'ir/hc16xx-ir-timing.h', 'ir/rc-vf320.c'):
        assert sha(ext / name) == base['repro_source_sha256']['external-source/' + name], name

    # Kernel source delta against the running build's source state.
    changed = set(subprocess.check_output(['git', '-C', str(KSRC), 'status', '--porcelain'],
                                          text=True).splitlines())
    allowed = {' M drivers/tty/serial/8250/8250_of.c', ' M drivers/gpu/drm/tiny/Kconfig',
               ' M drivers/gpu/drm/tiny/Makefile', ' M drivers/video/fbdev/hc16xx-fb/hcfb.c',
               '?? drivers/gpu/drm/tiny/hc16xx-drm.c'}
    assert changed == allowed, changed
    assert sha(KSRC / 'drivers/tty/serial/8250/8250_of.c') == \
        sha(LM / 'worktrees/linux-audio-candidate/drivers/tty/serial/8250/8250_of.c')

    # Configuration delta: report every symbol whose value changed.
    old_cfg = set_symbols((BASE / 'config').read_text())
    new_cfg = set_symbols((staging / 'config').read_text())
    removed = sorted(k for k in old_cfg if k not in new_cfg)
    assert not removed, removed
    config_changes = {k: [old_cfg.get(k), new_cfg[k]] for k in sorted(new_cfg)
                      if old_cfg.get(k) != new_cfg[k]}
    builtin_added = sorted(k for k, (o, n) in config_changes.items() if n == 'y')
    module_added = sorted(k for k, (o, n) in config_changes.items() if n == 'm')

    # Modules.
    rootfs = staging / 'rootfs'
    mods = rootfs / 'lib/modules' / RELEASE
    extra = mods / 'extra'
    extra.mkdir(exist_ok=True)
    for source in (ext / 'audio/kernel/snd-vf320.ko', ext / 'ir/hc16xx-ir.ko', ext / 'ir/rc-vf320.ko'):
        shutil.copy2(source, extra / source.name)
    subprocess.run(['depmod', '-b', str(rootfs), RELEASE], check=True)
    paths = sorted(mods.rglob('*.ko'))
    oldmods = BASE / 'rootfs/lib/modules' / BASE_RELEASE
    new_set = {str(p.relative_to(mods)) for p in paths}
    old_set = {str(p.relative_to(oldmods)) for p in oldmods.rglob('*.ko')}
    assert old_set - new_set == set(), ('modules lost', old_set - new_set)
    assert new_set - old_set == NEW_MODULES, ('unexpected module set', new_set - old_set)
    symbols = {}
    for line in (staging / 'Module.symvers').read_text().splitlines():
        crc, symbol = line.split()[:2]
        symbols[symbol] = int(crc, 16)
    exported_by_modules = {}
    imports = {}
    for path in paths:
        assert text(['modinfo', '-F', 'vermagic', path]).split()[0] == RELEASE, path
        rows = text(['modprobe', '--dump-modversions', path]).splitlines()
        for row in rows:
            crc, symbol = row.split()
            assert symbols.get(symbol) == int(crc, 16), (path.name, symbol)
        imports[str(path.relative_to(mods))] = len(rows)
    old_symbols = {}
    for line in (BASE / 'Module.symvers').read_text().splitlines():
        crc, symbol = line.split()[:2]
        old_symbols[symbol] = int(crc, 16)
    common = set(symbols) & set(old_symbols)
    crc_changed = sorted(s for s in common if symbols[s] != old_symbols[s])
    audit = {
        'kernel_release': RELEASE,
        'all_module_vermagics_match': True,
        'all_imported_symbol_crcs_match_module_symvers': True,
        'module_count': len(paths),
        'modules_added_vs_audio1_uart1': sorted(new_set - old_set),
        'modules_lost_vs_audio1_uart1': [],
        'import_counts_extra_and_drm': {k: v for k, v in imports.items()
                                        if k.startswith('extra/') or k in NEW_MODULES
                                        or k.endswith('hc16xx_fb.ko')},
        'exported_symbols': len(symbols),
        'exported_symbols_audio1_uart1': len(old_symbols),
        'symbols_only_in_drm1': len(set(symbols) - set(old_symbols)),
        'symbols_only_in_audio1_uart1': sorted(set(old_symbols) - set(symbols)),
        'common_symbols_with_changed_crc': len(crc_changed),
        'common_symbols_with_changed_crc_sample': crc_changed[:20],
    }
    (staging / 'abi-audit.json').write_text(json.dumps(audit, indent=2) + '\n')

    # Reproduction material.
    repro = staging / 'repro'
    repro.mkdir(exist_ok=True)
    for path in (HERE / 'build_drm1.sh', HERE / 'package_drm1.py', HERE / 'gen_hwcheck.py',
                 HERE / 'gen_blitcheck.py', HERE / 'README-drm1.md',
                 LM / 'port-kit/tools/hc16xx-drmtest.c', KSRC / 'drivers/gpu/drm/tiny/hc16xx-drm.c',
                 args.hostcheck / 'hwcheck.log', args.hostcheck / 'blitcheck.log'):
        shutil.copy2(path, repro / ('README.md' if path.name == 'README-drm1.md' else path.name))
    with tempfile.TemporaryDirectory() as tmp:
        env = dict(os.environ, GIT_INDEX_FILE=str(Path(tmp) / 'index'))
        subprocess.run(['git', '-C', str(KSRC), 'read-tree', 'HEAD'], check=True, env=env)
        subprocess.run(['git', '-C', str(KSRC), 'add', '-A', '--', 'drivers/tty/serial/8250/8250_of.c',
                        'drivers/gpu/drm/tiny', 'drivers/video/fbdev/hc16xx-fb/hcfb.c'],
                       check=True, env=env)
        patch = subprocess.check_output(['git', '-C', str(KSRC), 'diff', '--cached', '--binary', 'HEAD'],
                                        text=True, env=env)
    (repro / 'applied-kernel.patch').write_text(patch)
    assert 'hc16xx-drm.c' in patch and '8250_of.c' in patch
    (repro / 'config.diff').write_text(''.join(difflib.unified_diff(
        (BASE / 'config').read_text().splitlines(keepends=True),
        (staging / 'config').read_text().splitlines(keepends=True),
        fromfile='audio1-uart1/config', tofile='drm1/config')))
    for prefix in ('audio', 'ir'):
        for path in sorted((ext / prefix).rglob('*')):
            if path.is_file() and (path.suffix in ('.c', '.h') and not path.name.endswith('.mod.c')
                                   or path.name == 'Makefile'):
                dest = repro / 'external-source' / prefix / path.relative_to(ext / prefix)
                dest.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(path, dest)

    tool = rootfs / 'usr/local/bin/hc16xx-drmtest'
    tool.chmod(0o755)
    with tarfile.open(staging / 'modules-drm1.tar.gz', 'w:gz') as archive:
        archive.add(mods, arcname='lib/modules/' + RELEASE)
        archive.add(tool, arcname='usr/local/bin/hc16xx-drmtest')

    manifest['abi_audit'] = audit
    manifest['drm'] = {
        'driver': 'hc16xx-drm', 'kms': '1 CRTC, 1 primary plane, LVDS encoder + fixed-mode connector',
        'mode': '1280x720@60 (1360x760 total, 62016 kHz; stock firmware DT timing-para)',
        'formats': ['XRGB8888', 'ARGB8888'], 'scanout': 'ARGB8888 at DT buffer-phy-static, stored bottom-up',
        'vblank': 'DRM vblank timer (no interrupt)', 'fbdev_emulation': True,
        'hardware_validated': False, 'autoload_config_added': False,
        'binds_to': 'hichip,hc16xx-fb (same node as hc16xx_fb; no module alias)',
        'host_checks': {'gma_programming_identical_to_hcfb': (args.hostcheck / 'hwcheck.log').read_text().splitlines()[-1],
                        'flip_blit_model': (args.hostcheck / 'blitcheck.log').read_text().splitlines()[-1]},
        'test_tool': 'usr/local/bin/hc16xx-drmtest', 'test_tool_sha256': sha(tool),
        'why_new_kernel': 'DRM selects built-in bool options absent from audio1-uart1',
        'builtin_options_added': builtin_added, 'module_options_added': module_added,
        'config_changes': config_changes,
    }
    manifest['base_preserved'] = {
        'frozen_base': 'linux-mainline-audio1-uart1-r1',
        'frozen_base_manifest_sha256': sha(BASE / 'manifest.json'),
        'source_head_identical': True, 'dts_identical': True, 'dtb_byte_identical': dtb_identical,
        'initramfs_members_identical': True, 'initramfs_archive_byte_identical': old_cpio == new_cpio,
        'wifi_source_identical': True, 'audio_ir_source_identical': True,
        'uart_patch_identical': True,
        'fbdev_driver_change': 'hcfb_remove() unregisters the framebuffer, fb_ops.owner set (not hardware-tested)',
        'audio_userspace_note': 'vf-audio-probe/companion allow only the audio1 and audio1-uart1 releases; not included here',
    }
    manifest['repro_source_sha256'] = {
        str(p.relative_to(repro)): sha(p) for p in sorted(repro.rglob('*')) if p.is_file()}
    manifest['sha256'] = {str(p.relative_to(staging)): sha(p) for p in sorted(staging.rglob('*'))
                          if p.is_file() and not p.is_symlink() and p.name not in ('manifest.json', 'SHA256SUMS')}
    (staging / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
    sums = dict(manifest['sha256'], **{'manifest.json': sha(staging / 'manifest.json')})
    (staging / 'SHA256SUMS').write_text(''.join(f'{h}  {name}\n' for name, h in sorted(sums.items())))
    staging.rename(out)
    print(json.dumps({'out': str(out), 'kernel_release': RELEASE, 'modules': len(paths),
                      'builtin_options_added': builtin_added,
                      'manifest_sha256': sha(out / 'manifest.json'),
                      'uimage_sha256': sha(out / 'vmlinux.uImage'), 'dtb_sha256': sha(out / 'dtb.bin')},
                     indent=1))


if __name__ == '__main__':
    main()
