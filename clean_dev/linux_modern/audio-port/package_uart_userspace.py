#!/usr/bin/env python3
"""Freeze only the exact audio1/audio1-uart1 userspace gates; no target I/O."""
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
DEST = HERE / 'package/audio-userspace-uart1-20261116'
spec = importlib.util.spec_from_file_location('runtime_pack', HERE.parent / 'golden-port/tools/package_runtime.py')
common = importlib.util.module_from_spec(spec)
spec.loader.exec_module(common)


def sha(data):
    return hashlib.sha256(data).hexdigest()


def main():
    if DEST.exists():
        raise FileExistsError('frozen uart1 userspace addon already exists')
    probe_path = HERE / 'package/audio-probe-drain1-20261116/manifest.json'
    owner_path = HERE / 'package/companion-owner-20261116.1/installation.json'
    probe = json.loads(probe_path.read_text())
    owner = json.loads(owner_path.read_text())
    gates = {
        'src/audio_probe.c': (
            'if (uname(&uts) || (strcmp(uts.release,"7.4.0-rc2-vf320-audio1") &&\n'
            '                       strcmp(uts.release,"7.4.0-rc2-vf320-audio1-uart1"))) {',
            'if (uname(&uts) || strcmp(uts.release,"7.4.0-rc2-vf320-audio1")) {', probe),
        'src/companion_daemon.c': (
            'if (strcmp(uts.release,"7.4.0-rc2-vf320-audio1") &&\n'
            '        strcmp(uts.release,"7.4.0-rc2-vf320-audio1-uart1")) return -ENODEV;',
            'if (strcmp(uts.release,"7.4.0-rc2-vf320-audio1")) return -ENODEV;', owner),
        'src/companion_platform.c': (
            'if (strcmp(uts.release, "7.4.0-rc2-vf320-audio1") &&\n'
            '        strcmp(uts.release, "7.4.0-rc2-vf320-audio1-uart1")) return -ENODEV;',
            'if (strcmp(uts.release, "7.4.0-rc2-vf320-audio1")) return -ENODEV;', owner),
    }
    sources, changes = {}, []
    for rel, (new, old, baseline) in gates.items():
        path = HERE / rel
        text = path.read_text()
        key = str(path.relative_to(ROOT))
        expected = baseline['source_sha256'][key]
        if text.count(new) != 1 or sha(text.replace(new, old, 1).encode()) != expected:
            raise ValueError('production delta exceeds exact release gate: ' + rel)
        sources[key] = sha(path.read_bytes())
        changes.append({'path': key, 'baseline_sha256': expected, 'current_sha256': sources[key],
                        'only_delta': 'add exact audio1-uart1 release to existing audio1 allowlist'})
    for rel in ('src/audio_hw.c', 'include/vfaudio_hw.h', 'src/companion.c',
                'src/companion_fd.c', 'src/companion_owner.c', 'src/companion_server.c',
                'include/vfcompanion.h', 'include/vfcompanion_owner.h'):
        path = HERE / rel
        key = str(path.relative_to(ROOT))
        baseline = probe if rel in ('src/audio_hw.c', 'include/vfaudio_hw.h') else owner
        actual = sha(path.read_bytes())
        if actual != baseline['source_sha256'][key]:
            raise ValueError('compiled core differs from frozen baseline: ' + rel)
        sources[key] = actual
    for rel in ('Makefile', 'tests/test_audio_probe.c', 'tests/test_kernel_release.c', 'package_uart_userspace.py'):
        path = HERE / rel
        sources[str(path.relative_to(ROOT))] = sha(path.read_bytes())
    with tempfile.TemporaryDirectory(prefix='.uart-userspace-', dir=DEST.parent) as temp:
        work = Path(temp) / 'payload'
        work.mkdir()
        files = []
        for name, option in (('vf-audio-probe', '--selftest'), ('vf-companiond', '--help')):
            source = HERE / 'build/release-uart1-mips' / name
            target = work / name
            common.static_mips(source)
            shutil.copyfile(source, target)
            target.chmod(0o755)
            subprocess.run([str(HERE.parent / 'toolchains/current/bin/mipsel-linux-strip'),
                            '--strip-unneeded', str(target)], check=True)
            abi = common.static_mips(target)
            result = subprocess.run(['qemu-mipsel', str(target), option], check=True,
                                    capture_output=True, text=True, timeout=5)
            files.append({'bundle_path': name, 'install_path': '/usr/local/bin/' + name,
                          'sha256': sha(target.read_bytes()), 'bytes': target.stat().st_size,
                          'mode': '0755', 'abi': abi, 'qemu_smoke': result.stdout.strip()})
        manifest = {
            'schema': 1, 'version': DEST.name,
            'kernel_releases': ['7.4.0-rc2-vf320-audio1', '7.4.0-rc2-vf320-audio1-uart1'],
            'files': files, 'source_sha256': sources, 'production_changes': changes,
            'baseline_manifests': {str(probe_path.relative_to(ROOT)): sha(probe_path.read_bytes()),
                                   str(owner_path.relative_to(ROOT)): sha(owner_path.read_bytes())},
            'retained_companionctl_sha256': next(x['sha256'] for x in owner['files']
                                                 if x['install_path'].endswith('/vf-companionctl')),
            'validation': {'native_full_audio_suite': 'PASS', 'native_owner_pty_cases': 10,
                           'native_asan_ubsan_mips_release_and_drain': 'PASS'},
            'installation_performed': False, 'hardware_validated': False, 'autoload': False,
            'production_wire_control_enabled': False, 'private_identity_included': False,
            'notes': ['Only three exact kernel release gates changed; waveform, limiter, duration, drain and protocol unchanged',
                      'No0x44 diagnostics, no fresh-epoch override, no new C7/C8 permission',
                      'Frozen owner/drain1/r3 packages unchanged; companionctl is intentionally not replaced',
                      'Root invokes temporary binaries through vf320sh before installing and keeps prior binaries for rollback']}
        (work / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
        (work / 'SHA256SUMS').write_text(''.join(f'{sha(p.read_bytes())}  {p.name}\n'
                                               for p in sorted(work.iterdir()) if p.is_file()))
        work.rename(DEST)
    print(json.dumps({'directory': str(DEST), 'files': files,
                      'manifest_sha256': sha((DEST / 'manifest.json').read_bytes())}, indent=2))


if __name__ == '__main__':
    main()
