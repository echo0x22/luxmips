"""The DHCP hook must remain directly executable in a shipped core package."""
import io
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[3]
BUILDER = ROOT / "luxmips/prism/host/prism-build"
HOOK = ROOT / "luxmips/distro/profile/etc/lux.d/udhcpc.script"


class CorePackageTest(unittest.TestCase):
    def build(self, *, broken=False):
        temp = tempfile.TemporaryDirectory(prefix="vf320-core-package-")
        self.addCleanup(temp.cleanup)
        root = Path(temp.name)
        payload = root / "payload"
        hook = payload / "etc/lux.d/udhcpc.script"
        hook.parent.mkdir(parents=True)
        shutil.copy2(HOOK, hook)
        if broken:
            hook.chmod(0o644)
        result = subprocess.run([
            str(BUILDER), str(payload), "--name", "luxmips-core",
            "--version", "test", "--class", "core", "-o", str(root),
        ], capture_output=True, text=True, timeout=10)
        return result, root / "luxmips-core_test_mipsel.prism"

    def test_refuses_nonexecutable_dhcp_hook_before_producing_package(self):
        result, package = self.build(broken=True)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("udhcpc.script must be executable", result.stderr)
        self.assertFalse(package.exists())

    def test_profile_hook_is_executable_in_manifest_and_payload(self):
        result, package = self.build()
        self.assertEqual(result.returncode, 0, result.stderr)
        with tarfile.open(package) as outer:
            manifest = outer.extractfile("manifest").read().decode()
            entry = next(line for line in manifest.splitlines()
                         if line.endswith(" /etc/lux.d/udhcpc.script"))
            self.assertEqual(entry.split()[0:2], ["F", "755"])
            with tarfile.open(fileobj=io.BytesIO(outer.extractfile("data.tar.gz").read())) as inner:
                member = inner.getmember("./etc/lux.d/udhcpc.script")
                self.assertEqual(member.mode, 0o755)
                self.assertEqual(inner.extractfile(member).read(), HOOK.read_bytes())


if __name__ == "__main__":
    unittest.main()
