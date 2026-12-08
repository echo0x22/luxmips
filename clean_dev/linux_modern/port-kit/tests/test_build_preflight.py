"""Host-only regression coverage for build preflight and artifact integrity."""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / 'build-mainline.sh'


class BuildPreflight(unittest.TestCase):
    def setUp(self):
        scratch = SCRIPT.parents[3] / 'scratchpad/mainline-20261115'
        scratch.mkdir(parents=True, exist_ok=True)
        self.tmp = tempfile.TemporaryDirectory(prefix='build-check-', dir=scratch)
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.lm = self.root / 'clean_dev/linux_modern'
        self.kit = self.lm / 'port-kit'
        self.kit.mkdir(parents=True)
        self.script = self.kit / SCRIPT.name
        shutil.copyfile(SCRIPT, self.script)
        initramfs = self.kit / 'initramfs'
        initramfs.mkdir()
        (initramfs / 'initramfs.spec').write_text('')
        (initramfs / 'busybox').write_text('fixture\n')
        (initramfs / 'busybox').chmod(0o755)
        self.dts = self.kit / 'dts/hc16xx-d3100-staticfb-turbo1008-luxroot.dts'
        self.dts.parent.mkdir()
        self.dts.write_bytes((SCRIPT.parent / 'dts' / self.dts.name).read_bytes())
        template = self.lm / 'linux/vmlinux.uImage'
        template.parent.mkdir()
        template.write_bytes(b'fixture')
        self.src = self.lm / 'worktrees/linux-7.4-rc5'
        board = self.src / 'arch/mips/hc16xx'
        board.mkdir(parents=True)
        (board / 'Makefile').write_text('obj-y += board.o\n')
        self.board = board / 'board.c'
        self.board.write_text('/* working source must survive preflight */\n')
        self.config = self.src / '.config'
        self.config.write_text('CONFIG_HICHIP_HC16XX=y\nCONFIG_PAGE_SIZE_4KB=y\n'
                               'CONFIG_F2FS_FS=y\nCONFIG_USB_MUSB_HC16XX=y\n')
        (self.src / 'Makefile').write_text('all:\n\t@false\n')
        toolbin = self.root / 'bin'
        toolbin.mkdir()
        compiler = toolbin / 'mipsel-linux-gcc'
        compiler.write_text('#!/bin/sh\necho test-compiler\n')
        compiler.chmod(0o755)
        self.env = dict(os.environ, KSRC=str(self.src), TC_BIN=str(toolbin),
                        CROSS_COMPILE='mipsel-linux-', WIFI_SRC='',
                        OUT=str(self.root / 'artifacts'))
        self.env.pop('DTS', None)
        self.env.pop('TEMPLATE', None)

    def run_check(self):
        return subprocess.run(['bash', str(self.script), '--check'], env=self.env,
                              capture_output=True, text=True, timeout=10)

    def test_default_uses_primary_mainline_tree_and_safe_71m_dts(self):
        del self.env['KSRC']
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(str(self.src), result.stdout)
        self.assertIn('mem=71M', self.dts.read_text())
        self.assertFalse((self.root / 'artifacts').exists())

    def test_preflight_accepts_explicit_older_source_and_dts(self):
        older = self.root / 'older-kernel'
        self.src.rename(older)
        self.env['KSRC'] = str(older)
        alternate = self.root / 'reviewed.dts'
        self.dts.rename(alternate)
        self.env['DTS'] = str(alternate)
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(str(older), result.stdout)

    def test_preflight_preserves_existing_config_and_board_source(self):
        config, board = self.config.read_bytes(), self.board.read_bytes()
        result = self.run_check()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(self.config.read_bytes(), config)
        self.assertEqual(self.board.read_bytes(), board)
        self.assertFalse((self.root / 'artifacts').exists())

    def test_f2fs_profile_rejects_16k_pages_without_rewriting_config(self):
        self.config.write_text(self.config.read_text().replace('PAGE_SIZE_4KB', 'PAGE_SIZE_16KB'))
        config = self.config.read_bytes()
        result = self.run_check()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('4 KiB', result.stdout + result.stderr)
        self.assertEqual(self.config.read_bytes(), config)

    def prepare_build(self):
        """Keep packaging real; replace only compiler/kernel build boundaries."""
        scripts = self.root / 'scripts'
        scripts.mkdir()
        shutil.copyfile(SCRIPT.parents[3] / 'scripts/mk_linux_uimage.py',
                        scripts / 'mk_linux_uimage.py')
        source = self.kit / 'initramfs/init'
        source.write_bytes(b'#!/bin/sh\nexec /bin/sh\n')
        (source.parent / 'initramfs.spec').write_text(
            f'file /init {source} 0755 0 0\n')
        cpio = bytearray()
        for name, data in [('init', source.read_bytes()), ('TRAILER!!!', b'')]:
            fields = [1, 0o100755, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(name) + 1, 0]
            cpio.extend(b'070701' + ''.join(f'{n:08x}' for n in fields).encode())
            cpio.extend(name.encode() + b'\0')
            cpio.extend(b'\0' * (-len(cpio) % 4))
            cpio.extend(data)
            cpio.extend(b'\0' * (-len(cpio) % 4))
        (self.src / 'usr').mkdir()
        (self.src / 'usr/initramfs_data.cpio').write_bytes(cpio)
        # 7.4 retains the raw CPIO above; the compressed include has a new name.
        (self.src / 'usr/initramfs_inc_data').write_bytes(b'compressed include')
        (self.src / 'vmlinux').write_bytes(b'kernel payload')
        (self.src / 'Module.symvers').write_text('fixture symbol\n')
        (self.src / 'fixture.ko').write_bytes(b'final kernel module')
        (self.src / 'scripts/dtc').mkdir(parents=True)
        for target, text in {
                self.src / 'scripts/config': '#!/bin/sh\nexit 0\n',
                self.src / 'scripts/dtc/dtc': '#!/bin/sh\ncp "$8" "$7"\n',
                self.root / 'bin/mipsel-linux-objcopy': '#!/bin/sh\nfor arg; do previous="$last"; last="$arg"; done\ncp "$previous" "$last"\n',
                self.root / 'bin/mipsel-linux-readelf': '#!/bin/sh\necho "  Entry point address: 0x80010000"\n',
        }.items():
            target.write_text(text)
            target.chmod(0o755)
        (self.src / 'Makefile').write_text(
            'ifeq ($(origin LOCALVERSION),undefined)\n'
            '$(error LOCALVERSION must be exported)\n'
            'endif\n'
            '.PHONY: olddefconfig vmlinux modules modules_install\n'
            'olddefconfig:\n'
            '\t@mkdir -p include/config\n'
            '\t@printf "%s\\n" "7.4.0-rc2-vf320-g23c62304$(LOCALVERSION)" > include/config/kernel.release\n'
            'vmlinux modules:\n\t@:\n'
            'modules_install:\n'
            '\t@mkdir -p "$(INSTALL_MOD_PATH)/lib/modules/$$(cat include/config/kernel.release)"\n'
            '\t@cp fixture.ko "$(INSTALL_MOD_PATH)/lib/modules/$$(cat include/config/kernel.release)/fixture.ko"\n'
            '\t@printf "fixture.ko:\\n" > "$(INSTALL_MOD_PATH)/lib/modules/$$(cat include/config/kernel.release)/modules.dep"\n'
            '\t@ln -s "$(CURDIR)" "$(INSTALL_MOD_PATH)/lib/modules/$$(cat include/config/kernel.release)/build"\n')
        # mk_linux_uimage reads the template's boot fields and recomputes CRCs.
        (self.lm / 'linux/vmlinux.uImage').write_bytes(struct.pack(
            '>7I4B32s', 0x27051956, 0, 0, 0, 0x80000000, 0x80000000, 0,
            5, 5, 2, 1, b'VF320'))
        subprocess.run(['git', 'init', '-q', str(self.src)], check=True)
        subprocess.run(['git', '-C', str(self.src), 'add', '.'], check=True)
        subprocess.run(['git', '-C', str(self.src), '-c', 'user.name=Build Test',
                        '-c', 'user.email=build@example.invalid', 'commit', '-qm', 'fixture'],
                       check=True)
        self.env.pop('LOCALVERSION', None)

    def run_build(self):
        return subprocess.run(['bash', str(self.script)], env=self.env,
                              capture_output=True, text=True, timeout=20)

    def test_build_exports_empty_localversion_and_hashes_final_artifacts(self):
        self.prepare_build()
        result = self.run_build()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        out = self.root / 'artifacts'
        manifest = json.loads((out / 'manifest.json').read_text())
        self.assertEqual(manifest['kernel_release'], '7.4.0-rc2-vf320-g23c62304')
        self.assertEqual((out / 'board.dts').read_bytes(), self.dts.read_bytes())
        self.assertEqual((out / 'initramfs-inputs/embedded.cpio').read_bytes(),
                         (self.src / 'usr/initramfs_data.cpio').read_bytes())
        self.assertEqual((out / 'initramfs-inputs/files/init').read_bytes(),
                         (self.kit / 'initramfs/init').read_bytes())
        self.assertTrue(manifest['uimage_crcs_valid'])
        self.assertFalse((out / 'rootfs/lib/modules' / manifest['kernel_release'] / 'build').exists())
        actual = {str(p.relative_to(out)): hashlib.sha256(p.read_bytes()).hexdigest()
                  for p in out.rglob('*') if p.is_file() and p.name != 'manifest.json'}
        self.assertEqual(manifest['sha256'], actual)
        self.assertIn('rootfs/lib/modules/7.4.0-rc2-vf320-g23c62304/modules.dep', actual)

    def test_build_preserves_explicit_localversion(self):
        self.prepare_build()
        self.env['LOCALVERSION'] = '-review'
        result = self.run_build()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        manifest = json.loads((self.root / 'artifacts/manifest.json').read_text())
        self.assertEqual(manifest['kernel_release'], '7.4.0-rc2-vf320-g23c62304-review')

    def test_build_rejects_initramfs_source_changed_after_archive_generation(self):
        self.prepare_build()
        source = self.kit / 'initramfs/init'
        source.write_bytes(b'changed after kernel generated CPIO\n')
        result = self.run_build()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('initramfs source changed after build', result.stdout + result.stderr)
        self.assertFalse((self.root / 'artifacts/manifest.json').exists())


if __name__ == '__main__':
    unittest.main()
