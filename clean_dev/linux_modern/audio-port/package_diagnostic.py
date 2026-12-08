#!/usr/bin/env python3
"""Build/freeze the explicit diagnostic addon. Host only; never installs it."""
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import subprocess
import tempfile

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
DEST = HERE / 'package/companion-audio-diagnostic-20261116.1'
SESSION = ROOT / 'scratchpad/boot-uart-sound-20261115'
TC = HERE.parent / 'toolchain-7x/bin'


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    if DEST.exists():
        raise FileExistsError('immutable diagnostic package already exists')
    baseline_path = HERE / 'package/audio-userspace-uart1-20261116/manifest.json'
    if sha(baseline_path) != '9efb7c54afa4c3a2610d9ebf4ec19042e5b2bcb3d931bf89c1c52cc61c3c24b6':
        raise ValueError('release-allowlist baseline changed')
    baseline = json.loads(baseline_path.read_text())
    core = ('src/audio_probe.c', 'src/audio_hw.c', 'include/vfaudio_hw.h',
            'src/companion_daemon.c', 'src/companion_platform.c',
            'src/companion.c', 'src/companion_fd.c',
            'include/vfcompanion.h', 'include/vfcompanion_owner.h')
    for rel in core:
        path = HERE / rel
        if sha(path) != baseline['source_sha256'][str(path.relative_to(ROOT))]:
            raise ValueError('compiled production source changed: ' + rel)
    source_paths = (*core, 'src/companion_diagnostic.c',
                    'src/companion_diagnostic_main.c', 'include/vfcompanion_diagnostic.h',
                    'tests/test_companion_diagnostic.c', 'Makefile', 'package_diagnostic.py')
    sources = {rel: sha(HERE / rel) for rel in source_paths}
    evidence = ('audio-diag-native.log', 'audio-diag-asan.log',
                'audio-diag-mips-test.log', 'diag-mute-race-fixed.log')
    for name in evidence:
        data = (SESSION / name).read_text()
        expected = 'POST_REAP_ENABLED=0' if name.startswith('diag-mute') else 'PASS diagnostic framing'
        if expected not in data:
            raise ValueError('missing targeted passing evidence: ' + name)
    spec = importlib.util.spec_from_file_location('runtime_pack',
        HERE.parent / 'golden-port/tools/package_runtime.py')
    common = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(common)
    with tempfile.TemporaryDirectory(prefix='.audio-diag-', dir=DEST.parent) as temp:
        temp = Path(temp)
        out, payload = temp / 'build', temp / 'payload'
        payload.mkdir()
        command = ['make', '-C', str(HERE), 'OUT=' + str(out),
                   'CC=' + str(TC / 'mipsel-linux-gcc'),
                   'AR=' + str(TC / 'mipsel-linux-ar'),
                   'CFLAGS=-Os -std=c11 -Wall -Wextra -Werror -mips32r2 -mabi=32',
                   'LDFLAGS=-static', '-j2', 'diagnostic']
        build = subprocess.run(command, check=True, capture_output=True, text=True, timeout=120)
        (payload / 'build.log').write_text(build.stdout + build.stderr)
        binary = payload / 'vf-companion-audio-diag'
        shutil.copyfile(out / binary.name, binary)
        binary.chmod(0o755)
        subprocess.run([str(TC / 'mipsel-linux-strip'), '--strip-unneeded', str(binary)], check=True)
        abi = common.static_mips(binary)
        smoke = subprocess.run(['qemu-mipsel', str(binary), '--selftest'],
                               check=True, capture_output=True, text=True, timeout=5)
        if '250ms' not in smoke.stdout or '<=127' not in smoke.stdout:
            raise ValueError('unexpected embedded waveform selftest')
        for rel, expected in sources.items():
            source = HERE / rel
            if sha(source) != expected:
                raise ValueError('source changed during build: ' + rel)
            target = payload / 'sources' / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
        (payload / 'evidence').mkdir()
        for name in evidence:
            shutil.copyfile(SESSION / name, payload / 'evidence' / name)
        shutil.copyfile(HERE / 'DIAGNOSTIC.md', payload / 'README.md')
        manifest = {
            'schema': 1, 'version': DEST.name,
            'kernel_releases': ['7.4.0-rc2-vf320-audio1', '7.4.0-rc2-vf320-audio1-uart1'],
            'files': [{'bundle_path': binary.name, 'temporary_target_path': '/tmp/' + binary.name,
                       'sha256': sha(binary), 'bytes': binary.stat().st_size, 'mode': '0755', 'abi': abi}],
            'source_sha256': sources,
            'baseline_manifest_sha256': sha(baseline_path),
            'evidence_sha256': {name: sha(SESSION / name) for name in evidence},
            'qemu_selftest': smoke.stdout.strip(),
            'bounded_pcm': {'frames': 12000, 'rate': 48000, 'milliseconds': 250,
                            'channels': 2, 'format': 'S16_LE', 'absolute_sample_max': 127,
                            'mandatory_driver_limit': 128},
            'companion_outcome': 'UNKNOWN', 'fresh_hardware_epoch': False,
            'wire_sequence': ['C7=1', 'C8=1', 'C7=0', 'C7=1 cleanup if transport clean'],
            'guardian_deadline_ms': 1500, 'per_frame_deadline_ms': 150,
            'external_probe_executed': False,
            'gpio_mmio_writes': False, 't05_preflight_required': True,
            'production_owner_changed': False, 'autoload': False,
            'installation_performed': False, 'hardware_validated': False,
        }
        (payload / 'manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
        files = sorted(p for p in payload.rglob('*') if p.is_file())
        (payload / 'SHA256SUMS').write_text(''.join(
            f'{sha(p)}  {p.relative_to(payload)}\n' for p in files))
        payload.rename(DEST)
    print(json.dumps({'directory': str(DEST), 'binary_sha256': sha(DEST / binary.name),
                      'manifest_sha256': sha(DEST / 'manifest.json')}, indent=2))


if __name__ == '__main__':
    main()
