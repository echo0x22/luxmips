"""Host-only integration tests for Prism rolling package upgrades.

The production shell functions run against disposable package repositories,
databases, and payload targets. Network fetches are replaced by local copies;
package building, index generation, checksums, extraction, version decisions,
transactions, and installed-version state remain production behavior.
"""

import hashlib
import io
import os
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import tarfile
import unittest


PRISM_ROOT = Path(__file__).resolve().parents[1]
REPO_ROOT = PRISM_ROOT.parents[1]
PRISM = PRISM_ROOT / "device/usr/local/bin/prism"
ROOTFS_PRISM = REPO_ROOT / "luxmips/distro/rootfs/usr/local/bin/prism"
PRISM_BUILD = PRISM_ROOT / "host/prism-build"
PRISM_INDEX = PRISM_ROOT / "host/prism-index"
DISPATCH_MARKER = '\ncase "${1:-help}" in\n'


class UpgradeTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="prism-upgrade-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.repo = self.root / "repo"
        self.packages = self.repo / "packages"
        self.db = self.root / "db"
        self.payloads = self.root / "payloads"
        self.targets = self.root / "targets"
        self.packages.mkdir(parents=True)
        self.payloads.mkdir()
        self.targets.mkdir()

    def build_package(
        self, name, version, content=None, package_class="tool", requires="",
        files=None, kernel_release=None,
    ):
        payload = self.payloads / f"{name}-{version}"
        if files is None:
            files = {name: content if content is not None else version}
        for relative, file_content in files.items():
            target = self.targets / relative
            rooted_target = payload / str(target).lstrip("/")
            rooted_target.parent.mkdir(parents=True, exist_ok=True)
            rooted_target.write_text(file_content)
        command = [
            str(PRISM_BUILD), str(payload), "--name", name,
            "--version", version, "--class", package_class,
            "--outdir", str(self.root),
        ]
        if requires:
            command.extend(("--requires", requires))
        if package_class in ("kernel", "driver") and kernel_release is None:
            kernel_release = "7.2.9-vf320+"
        if kernel_release:
            command.extend(("--kernel-release", kernel_release))
        result = subprocess.run(
            command,
            check=True, capture_output=True, text=True,
        )
        return Path(result.stdout.split("\t", 1)[0])

    def rewrite_manifest(self, package, transform):
        entries = []
        with tarfile.open(package) as archive:
            for member in archive.getmembers():
                stream = archive.extractfile(member)
                entries.append((member.name, member.mode, stream.read()))
        for index, (name, mode, data) in enumerate(entries):
            if name == "manifest":
                entries[index] = (name, mode, transform(data.decode()).encode())
        temporary = package.with_suffix(".rewrite")
        with tarfile.open(temporary, "w", format=tarfile.USTAR_FORMAT) as archive:
            for name, mode, data in entries:
                member = tarfile.TarInfo(name)
                member.size = len(data)
                member.mode = mode
                member.mtime = 0
                archive.addfile(member, io.BytesIO(data))
        temporary.replace(package)

    def publish(self, *packages):
        shutil.rmtree(self.packages)
        self.packages.mkdir()
        for package in packages:
            shutil.copy2(package, self.packages / package.name)
        return subprocess.run(
            [str(PRISM_INDEX), str(self.repo)], capture_output=True, text=True
        )

    def run_prism(self, commands, *args):
        production = PRISM.read_text()
        self.assertIn(DISPATCH_MARKER, production)
        functions = production.split(DISPATCH_MARKER, 1)[0]
        runner = self.root / "run-prism.sh"
        runner.write_text(
            functions
            + "\nDB=" + shlex.quote(str(self.db))
            + "\nindex_path=$DB/cache/index.tsv"
            + "\nTEST_REPO=" + shlex.quote(str(self.repo))
            + '\nfetch() { cp "$TEST_REPO/$1" "$2" || die "fetch failed: $1"; }\n'
            + commands + "\n"
        )
        return subprocess.run(
            ["sh", str(runner), *args], capture_output=True, text=True
        )

    def install_from_current_repo(self, *names):
        quoted = " ".join(shlex.quote(name) for name in names)
        return self.run_prism(
            "cmd_sync\nfor name in " + quoted
            + "; do cmd_install \"$name\" 0 || exit; done"
        )

    def seed_installed(self, name, version):
        directory = self.db / "installed" / name
        directory.mkdir(parents=True, exist_ok=True)
        (directory / "version").write_text(version + "\n")
        (directory / "manifest").write_text(
            f"Name: {name}\nVersion: {version}\nClass: tool\n"
        )
        (directory / "files").write_text("")

    def test_device_and_assembled_rootfs_scripts_are_identical(self):
        self.assertEqual(PRISM.read_bytes(), ROOTFS_PRISM.read_bytes())

    def test_index_publishes_only_deterministic_newest_version(self):
        older = self.build_package("rolling", "20261009.2")
        newer = self.build_package("rolling", "20261010.1")
        result = self.publish(newer, older)
        self.assertEqual(0, result.returncode, result.stderr)
        rows = (self.repo / "index.tsv").read_text().splitlines()
        self.assertEqual(1, len(rows))
        self.assertEqual("20261010.1", rows[0].split("\t")[1])

    def test_upgrade_all_installs_newer_and_skips_equal_and_missing(self):
        alpha_old = self.build_package(
            "alpha", "20261009.1", "alpha-old", package_class="driver"
        )
        alpha_new = self.build_package(
            "alpha", "20261010.1", "alpha-new", package_class="driver"
        )
        beta = self.build_package(
            "beta", "20261010.1", "beta-current", package_class="core"
        )
        self.assertEqual(0, self.publish(alpha_old, beta).returncode)
        installed = self.install_from_current_repo("alpha", "beta")
        self.assertEqual(0, installed.returncode, installed.stderr + installed.stdout)
        self.seed_installed("channel-missing", "20261009.1")

        self.assertEqual(0, self.publish(alpha_new, beta).returncode)
        result = self.run_prism('cmd_upgrade "$@"')
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.assertEqual("20261010.1", (self.db / "installed/alpha/version").read_text().strip())
        self.assertEqual("alpha-new", (self.targets / "alpha").read_text())
        self.assertIn("beta 20261010.1 already current", result.stdout)
        self.assertIn("channel-missing: absent from channel", result.stdout)
        self.assertIn("upgraded=1", result.stdout)
        self.assertIn("skipped=2", result.stdout)

    def test_named_missing_package_is_skipped(self):
        package = self.build_package("alpha", "20261010.1")
        self.assertEqual(0, self.publish(package).returncode)
        result = self.run_prism(
            'cmd_upgrade "$@"', "not-installed", "not-installed"
        )
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.assertIn("not-installed: not installed", result.stdout)
        self.assertIn("not-installed: duplicate request ignored", result.stdout)
        self.assertIn("skipped=1", result.stdout)

    def test_failed_package_does_not_prevent_later_upgrade(self):
        bad_old = self.build_package("a-bad", "20261009.1", "bad-old")
        good_old = self.build_package("z-good", "20261009.1", "good-old")
        self.assertEqual(0, self.publish(bad_old, good_old).returncode)
        installed = self.install_from_current_repo("a-bad", "z-good")
        self.assertEqual(0, installed.returncode, installed.stderr + installed.stdout)

        bad_new = self.build_package("a-bad", "20261010.1", "bad-new")
        good_new = self.build_package("z-good", "20261010.1", "good-new")
        self.assertEqual(0, self.publish(bad_new, good_new).returncode)
        with (self.packages / bad_new.name).open("ab") as stream:
            stream.write(b"corrupt-after-index")

        result = self.run_prism('cmd_upgrade "$@"')
        self.assertNotEqual(0, result.returncode)
        self.assertEqual("20261009.1", (self.db / "installed/a-bad/version").read_text().strip())
        self.assertEqual("20261010.1", (self.db / "installed/z-good/version").read_text().strip())
        self.assertEqual("good-new", (self.targets / "z-good").read_text())
        self.assertIn("failed=1", result.stdout)

    def test_missing_dependency_failure_does_not_collide_with_later_stage(self):
        bad_old = self.build_package("a-dependency", "20261009.1", "old")
        good_old = self.build_package("z-after", "20261009.1", "old")
        self.assertEqual(0, self.publish(bad_old, good_old).returncode)
        installed = self.install_from_current_repo("a-dependency", "z-after")
        self.assertEqual(0, installed.returncode, installed.stderr + installed.stdout)

        bad_new = self.build_package(
            "a-dependency", "20261010.1", "new", requires="not-installed"
        )
        good_new = self.build_package("z-after", "20261010.1", "new")
        self.assertEqual(0, self.publish(bad_new, good_new).returncode)
        result = self.run_prism('cmd_upgrade "$@"')
        self.assertNotEqual(0, result.returncode)
        self.assertIn("missing dependency", result.stderr)
        self.assertEqual("20261010.1", (self.db / "installed/z-after/version").read_text().strip())
        self.assertEqual([], list((self.db / "stage").iterdir()))

    def test_late_hash_failure_is_rejected_before_any_destination_write(self):
        package = self.build_package(
            "preflight", "20261010.1",
            files={"preflight-a": "first", "preflight-b": "second"},
        )
        second = self.targets / "preflight-b"

        def corrupt_second_hash(manifest):
            lines = []
            for line in manifest.splitlines():
                if line.startswith("F ") and line.endswith(f" {second}"):
                    fields = line.split(" ", 3)
                    fields[2] = "0" * 64
                    line = " ".join(fields)
                lines.append(line)
            return "\n".join(lines) + "\n"

        self.rewrite_manifest(package, corrupt_second_hash)
        result = self.run_prism('cmd_install_file "$1" 0', str(package))
        self.assertNotEqual(0, result.returncode)
        self.assertIn("payload preflight failed", result.stderr)
        self.assertFalse((self.targets / "preflight-a").exists())
        self.assertFalse(second.exists())

    def test_recover_removes_path_created_before_simulated_mid_write_failure(self):
        package = self.build_package(
            "recover-created", "20261010.1",
            files={"recover-a": "first", "recover-b": "second"},
        )
        result = self.run_prism(
            '''
copy_number=0
cp() {
    case "${2:-}" in
    *.prism-new)
        copy_number=$((copy_number + 1))
        [ "$copy_number" -eq 2 ] && return 1 ;;
    esac
    command cp "$@"
}
cmd_install_file "$1" 0
''',
            str(package),
        )
        self.assertNotEqual(0, result.returncode)
        self.assertTrue((self.targets / "recover-a").exists())
        recovered = self.run_prism("cmd_recover")
        self.assertEqual(0, recovered.returncode, recovered.stderr + recovered.stdout)
        self.assertFalse((self.targets / "recover-a").exists())
        self.assertFalse((self.targets / "recover-b").exists())

    def test_duplicate_manifest_key_is_rejected_by_host_and_device(self):
        package = self.build_package("duplicate-field", "20261010.1")
        self.rewrite_manifest(
            package,
            lambda manifest: manifest.replace(
                "Name: duplicate-field\n",
                "Name: duplicate-field\nName: other-identity\n",
                1,
            ),
        )
        self.packages.joinpath(package.name).write_bytes(package.read_bytes())
        indexed = subprocess.run(
            [str(PRISM_INDEX), str(self.repo)], capture_output=True, text=True
        )
        self.assertNotEqual(0, indexed.returncode)
        self.assertIn("duplicate manifest key", indexed.stderr)
        installed = self.run_prism('cmd_install_file "$1" 0', str(package))
        self.assertNotEqual(0, installed.returncode)
        self.assertIn("invalid package manifest", installed.stderr)

    def test_malformed_index_is_rejected_before_replacing_cache(self):
        package = self.build_package("alpha", "20261010.1")
        self.assertEqual(0, self.publish(package).returncode)
        synced = self.run_prism("cmd_sync")
        self.assertEqual(0, synced.returncode, synced.stderr + synced.stdout)
        cached = (self.db / "cache/index.tsv").read_bytes()

        fields = (self.repo / "index.tsv").read_text().rstrip("\n").split("\t")
        fields[6] = "../outside.prism"
        malformed = "\t".join(fields) + "\n"
        (self.repo / "index.tsv").write_text(malformed)
        digest = hashlib.sha256(malformed.encode()).hexdigest()
        (self.repo / "index.sha256").write_text(f"{digest}  index.tsv\n")

        result = self.run_prism('cmd_upgrade "$@"')
        self.assertNotEqual(0, result.returncode)
        self.assertIn("malformed index", result.stderr)
        self.assertEqual(cached, (self.db / "cache/index.tsv").read_bytes())

        second = self.build_package("beta", "20261010.1")
        self.assertEqual(0, self.publish(package, second).returncode)
        rows = (self.repo / "index.tsv").read_text().splitlines()
        self.assertEqual(2, len(rows))
        duplicate = rows[0] + "\n" + rows[1] + "\n" + rows[0] + "\n"
        (self.repo / "index.tsv").write_text(duplicate)
        digest = hashlib.sha256(duplicate.encode()).hexdigest()
        (self.repo / "index.sha256").write_text(f"{digest}  index.tsv\n")
        result = self.run_prism('cmd_upgrade "$@"')
        self.assertNotEqual(0, result.returncode)
        self.assertIn("duplicate index entry", result.stderr)
        self.assertEqual(cached, (self.db / "cache/index.tsv").read_bytes())

    def test_downgrade_requires_flag_and_protected_classes_are_skipped(self):
        app_new = self.build_package("app", "20261010.2", "app-new")
        app_old = self.build_package("app", "20261010.1", "app-old")
        self.assertEqual(0, self.publish(app_new).returncode)
        installed = self.install_from_current_repo("app")
        self.assertEqual(0, installed.returncode, installed.stderr + installed.stdout)

        self.assertEqual(0, self.publish(app_old).returncode)
        direct = self.run_prism("cmd_sync\ncmd_install app 0")
        self.assertNotEqual(0, direct.returncode)
        self.assertIn("refusing downgrade", direct.stderr)
        self.assertEqual(
            "20261010.2", (self.db / "installed/app/version").read_text().strip()
        )

        result = self.run_prism('cmd_upgrade "$@"')
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.assertEqual("20261010.2", (self.db / "installed/app/version").read_text().strip())
        self.assertIn("newer than channel", result.stdout)

        result = self.run_prism('cmd_upgrade "$@"', "--allow-downgrade", "app")
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.assertEqual("20261010.1", (self.db / "installed/app/version").read_text().strip())
        self.assertEqual("app-old", (self.targets / "app").read_text())

        kernel = self.build_package(
            "vf320-linux", "20261010.2", package_class="kernel",
            kernel_release="7.2.9-vf320+",
        )
        self.seed_installed("vf320-linux", "20261010.1")
        self.assertEqual(0, self.publish(kernel).returncode)
        result = self.run_prism('cmd_upgrade "$@"', "vf320-linux")
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.assertEqual(
            "20261010.1",
            (self.db / "installed/vf320-linux/version").read_text().strip(),
        )
        self.assertIn("class=kernel requires UltraUpgrade", result.stdout)

    def test_build_rejects_unsafe_name_and_version(self):
        payload = self.root / "empty-payload"
        payload.mkdir()
        for option, value in (("--name", "../escape"), ("--version", "1/2")):
            with self.subTest(option=option):
                args = [str(PRISM_BUILD), str(payload), "--name", "safe",
                        "--version", "20261010.1", "--outdir", str(self.root)]
                args[args.index(option) + 1] = value
                result = subprocess.run(args, capture_output=True, text=True)
                self.assertNotEqual(0, result.returncode)

    def test_build_emits_kernel_release_and_normalizes_dependencies(self):
        payload = self.root / "metadata-payload"
        payload.mkdir()
        command = [
            str(PRISM_BUILD), str(payload), "--name", "modules",
            "--version", "20261010.1", "--class", "driver",
            "--kernel-release", "7.2.9-vf320+",
            "--requires", "core,wireless", "--requires", "firmware",
            "--outdir", str(self.root),
        ]
        result = subprocess.run(command, capture_output=True, text=True)
        self.assertEqual(0, result.returncode, result.stderr)
        package = Path(result.stdout.split("\t", 1)[0])
        with tarfile.open(package) as archive:
            manifest = archive.extractfile("manifest").read().decode()
        self.assertEqual(1, manifest.count("Kernel-Release:"))
        self.assertIn("Kernel-Release: 7.2.9-vf320+\n", manifest)
        self.assertEqual(1, manifest.count("Requires:"))
        self.assertIn("Requires: core wireless firmware\n", manifest)

        without_release = subprocess.run(
            [
                str(PRISM_BUILD), str(payload), "--name", "modules-missing",
                "--version", "20261010.1", "--class", "driver",
                "--outdir", str(self.root),
            ],
            capture_output=True, text=True,
        )
        self.assertNotEqual(0, without_release.returncode)
        self.assertIn("requires --kernel-release", without_release.stderr)

    def test_remove_verify_and_info_accept_only_an_installed_package_name(self):
        alpha = self.build_package("alpha", "20261010.1", "alpha-file")
        beta = self.build_package("beta", "20261010.1", "beta-file")
        self.assertEqual(0, self.publish(alpha, beta).returncode)
        installed = self.install_from_current_repo("alpha", "beta")
        self.assertEqual(0, installed.returncode, installed.stderr + installed.stdout)
        (self.root / "db").joinpath("keep").mkdir()

        # An empty name is the whole database, "../cache" a directory beside it.
        for name in ("", "../cache", "../../db/keep", "alpha/../beta", "-rf"):
            result = self.run_prism('cmd_remove "$1"', name)
            self.assertNotEqual(0, result.returncode, name)
            self.assertIn("invalid package name", result.stderr)
            result = self.run_prism('cmd_info "$1"', name)
            self.assertNotEqual(0, result.returncode, name)
        self.assertTrue((self.db / "installed/alpha/manifest").is_file())
        self.assertTrue((self.db / "installed/beta/manifest").is_file())
        self.assertTrue(any((self.db / "cache").iterdir()))
        self.assertTrue((self.db / "keep").is_dir())
        self.assertEqual("alpha-file", (self.targets / "alpha").read_text())

        result = self.run_prism('cmd_verify "$1"', "")
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.assertIn("verify OK", result.stdout)
        result = self.run_prism('cmd_verify "$1"', "not-installed")
        self.assertNotEqual(0, result.returncode)
        self.assertIn("not installed: not-installed", result.stderr)
        self.assertNotIn("verify OK", result.stdout)

        (self.targets / "beta").write_text("changed on the device")
        result = self.run_prism('cmd_verify "$1"', "alpha")
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        for name in ("beta", ""):
            result = self.run_prism('cmd_verify "$1"', name)
            self.assertEqual(1, result.returncode, result.stderr + result.stdout)
            self.assertIn(f"MODIFIED beta {self.targets / 'beta'}", result.stdout)
            self.assertNotIn("verify OK", result.stdout)

        result = self.run_prism('cmd_remove "$1"', "alpha")
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.assertFalse((self.targets / "alpha").exists())
        self.assertFalse((self.db / "installed/alpha").exists())
        self.assertTrue((self.db / "installed/beta/manifest").is_file())

    def test_link_to_a_directory_is_packaged_as_a_link_and_installs(self):
        payload = self.payloads / "linked-1"
        base = payload / str(self.targets).lstrip("/")
        (base / "share/real").mkdir(parents=True)
        (base / "share/real/data").write_text("payload")
        (base / "share/current").symlink_to("real", target_is_directory=True)
        built = subprocess.run(
            [str(PRISM_BUILD), str(payload), "--name", "linked", "--version", "1",
             "--outdir", str(self.root)], check=True, capture_output=True, text=True)
        package = Path(built.stdout.split("\t", 1)[0])
        with tarfile.open(package) as archive:
            manifest = archive.extractfile("manifest").read().decode()
        self.assertIn(f"L real {self.targets}/share/current\n", manifest)
        self.assertNotIn(f" {self.targets}/share/current/data", manifest)
        self.assertFalse([line for line in manifest.splitlines()
                          if line.startswith("D ") and line.endswith("/share/current")])
        result = self.run_prism('cmd_install_file "$1" 0', str(package))
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.assertEqual("real", os.readlink(self.targets / "share/current"))
        self.assertEqual("payload", (self.targets / "share/current/data").read_text())

    def test_upgrade_replaces_an_installed_link_to_a_directory(self):
        # The new link replaces the old one; preflight must not follow it into the directory.
        def build(version, link_target):
            payload = self.payloads / f"linked-{version}"
            base = payload / str(self.targets).lstrip("/")
            for name in ("real", "other"):
                (base / "share" / name).mkdir(parents=True)
                (base / "share" / name / "data").write_text(name)
            (base / "share/current").symlink_to(link_target, target_is_directory=True)
            built = subprocess.run(
                [str(PRISM_BUILD), str(payload), "--name", "linked", "--version", version,
                 "--outdir", str(self.root)], check=True, capture_output=True, text=True)
            return Path(built.stdout.split("\t", 1)[0])

        first, second = build("1", "real"), build("2", "other")
        result = self.run_prism('cmd_install_file "$1" 0', str(first))
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        result = self.run_prism('cmd_install_file "$1" 0', str(second))
        self.assertEqual(0, result.returncode, result.stderr + result.stdout)
        self.assertIn("installed linked 2", result.stdout)
        self.assertEqual("other", os.readlink(self.targets / "share/current"))
        self.assertEqual("other", (self.targets / "share/current/data").read_text())
        self.assertEqual("real", (self.targets / "share/real/data").read_text())
        self.assertFalse((self.targets / "share/real/other").exists())
        self.assertEqual("2\n", (self.db / "installed/linked/version").read_text())

        # A real directory where the package wants a link is still refused before any write.
        (self.targets / "share/current").unlink()
        (self.targets / "share/current").mkdir()
        third = self.payloads / "linked-3"
        shutil.copytree(self.payloads / "linked-2", third, symlinks=True)
        built = subprocess.run(
            [str(PRISM_BUILD), str(third), "--name", "linked", "--version", "3",
             "--outdir", str(self.root)], check=True, capture_output=True, text=True)
        result = self.run_prism('cmd_install_file "$1" 0', built.stdout.split("\t", 1)[0])
        self.assertNotEqual(0, result.returncode)
        self.assertIn("payload preflight failed", result.stderr)
        self.assertTrue((self.targets / "share/current").is_dir())
        self.assertFalse((self.targets / "share/current").is_symlink())
        self.assertEqual("2\n", (self.db / "installed/linked/version").read_text())


if __name__ == "__main__":
    unittest.main()
