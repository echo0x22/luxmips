"""luxcopy on the host: files and trees, the state file, pause, cancel, move, failures."""
import os
import signal
import struct
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

BIN = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else "build/luxcopy-host")
MAGIC = 0x5950434C
RUN, PAUSED, DONE, FAILED, CANCELLED = 1, 2, 3, 4, 5


def state(path):
    raw = Path(path).read_bytes()
    magic, st, pid, ft, fd, bps, err, _pad, total, done = struct.unpack_from("<IIIIIIiIQQ", raw)
    name = raw[48:208].split(b"\0")[0].decode()
    return dict(magic=magic, state=st, pid=pid, files_total=ft, files_done=fd, bps=bps, err=err,
                total=total, done=done, name=name)


class LuxcopyTest(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="luxcopy-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.state = self.root / "state"

    def run_copy(self, *args):
        return subprocess.run([BIN, "--state", str(self.state), *map(str, args)],
                              capture_output=True, text=True, timeout=60)

    def big(self, name, mib):
        path = self.root / name
        with open(path, "wb") as f:
            for i in range(mib):
                f.write(bytes([i & 255]) * (1 << 20))
        return path

    def wait_state(self, want, seconds=10):
        end = time.time() + seconds
        while time.time() < end:
            if self.state.exists() and len(self.state.read_bytes()) >= 208 and state(self.state)["state"] in want:
                return state(self.state)
            time.sleep(0.02)
        self.fail(f"state never became {want}: {state(self.state) if self.state.exists() else None}")

    def test_file(self):
        src = self.big("a.bin", 3)
        result = self.run_copy(src, self.root / "b.bin")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.root / "b.bin").read_bytes(), src.read_bytes())
        self.assertFalse((self.root / "b.bin.part").exists())
        s = state(self.state)
        self.assertEqual((s["magic"], s["state"], s["total"], s["done"], s["files_total"], s["files_done"], s["name"]),
                         (MAGIC, DONE, 3 << 20, 3 << 20, 1, 1, "b.bin"))

    def test_tree_and_move_across(self):
        tree = self.root / "t"
        (tree / "sub/deep").mkdir(parents=True)
        (tree / "one.txt").write_text("one")
        (tree / "sub/two.txt").write_text("two" * 1000)
        (tree / "sub/deep/three.bin").write_bytes(os.urandom(200000))
        os.symlink("one.txt", tree / "link")
        result = self.run_copy(tree, self.root / "copy")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual((self.root / "copy/sub/deep/three.bin").read_bytes(), (tree / "sub/deep/three.bin").read_bytes())
        self.assertFalse((self.root / "copy/link").exists())      # links are left out
        s = state(self.state)
        self.assertEqual((s["state"], s["files_total"], s["files_done"], s["total"]), (DONE, 3, 3, 3 + 3000 + 200000))
        result = self.run_copy("--move", tree, self.root / "moved")   # the same file system: a rename
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(tree.exists())
        self.assertEqual((self.root / "moved/one.txt").read_text(), "one")
        self.assertEqual(state(self.state)["state"], DONE)

    def test_missing_source_fails_with_errno(self):
        result = self.run_copy(self.root / "nothing", self.root / "x")
        self.assertEqual(result.returncode, 1)
        s = state(self.state)
        self.assertEqual((s["state"], s["err"]), (FAILED, 2))
        self.assertFalse((self.root / "x").exists())
        self.assertFalse((self.root / "x.part").exists())

    def test_directory_into_itself_is_refused(self):
        (self.root / "d").mkdir()
        result = self.run_copy(self.root / "d", self.root / "d/inner")
        self.assertEqual(result.returncode, 1)
        self.assertFalse((self.root / "d/inner").exists())

    def slow_copy(self, src, dst, delay_ms=25, extra=()):
        """A copy that waits after every 64 KiB piece, so the test can act while it runs."""
        env = dict(os.environ, LUXCOPY_TEST_DELAY_MS=str(delay_ms))
        proc = subprocess.Popen([BIN, "--state", str(self.state), *extra, str(src), str(dst)], env=env)
        self.addCleanup(lambda: proc.poll() is None and proc.kill())
        return proc

    def test_pause_goes_on_and_finishes(self):
        src, dst = self.big("in.bin", 3), self.root / "out.bin"
        proc = self.slow_copy(src, dst)
        running = self.wait_state({RUN})
        self.assertEqual(running["pid"], proc.pid)
        os.kill(proc.pid, signal.SIGUSR1)
        paused = self.wait_state({PAUSED})
        time.sleep(0.4)
        still = state(self.state)
        self.assertEqual((still["state"], still["done"]), (PAUSED, state(self.state)["done"]))
        self.assertLess(still["done"], 3 << 20)
        self.assertGreaterEqual(still["done"], paused["done"])
        self.assertIsNone(proc.poll())
        os.kill(proc.pid, signal.SIGUSR1)
        self.assertEqual(proc.wait(timeout=20), 0)
        self.assertEqual(dst.read_bytes(), src.read_bytes())
        self.assertEqual(state(self.state)["state"], DONE)

    def test_cancel_removes_the_part(self):
        src, dst = self.big("in.bin", 3), self.root / "out.bin"
        proc = self.slow_copy(src, dst)
        self.wait_state({RUN})
        time.sleep(0.15)
        self.assertTrue((self.root / "out.bin.part").exists())
        os.kill(proc.pid, signal.SIGTERM)
        self.assertEqual(proc.wait(timeout=10), 2)
        s = state(self.state)
        self.assertEqual(s["state"], CANCELLED)
        self.assertLess(s["done"], 3 << 20)
        self.assertFalse(dst.exists())
        self.assertFalse((self.root / "out.bin.part").exists())

    def test_cancel_while_paused(self):
        src, dst = self.big("in.bin", 3), self.root / "out.bin"
        proc = self.slow_copy(src, dst)
        self.wait_state({RUN})
        os.kill(proc.pid, signal.SIGUSR1)
        self.wait_state({PAUSED})
        os.kill(proc.pid, signal.SIGTERM)
        self.assertEqual(proc.wait(timeout=10), 2)
        self.assertEqual(state(self.state)["state"], CANCELLED)
        self.assertFalse((self.root / "out.bin.part").exists())

    def test_cancelled_tree_leaves_no_half_directory(self):
        tree = self.root / "t"
        tree.mkdir()
        (tree / "a.txt").write_text("a")
        (tree / "b.bin").write_bytes(b"q" * (3 << 20))
        proc = self.slow_copy(tree, self.root / "copy")
        self.wait_state({RUN})
        time.sleep(0.2)
        os.kill(proc.pid, signal.SIGTERM)
        self.assertEqual(proc.wait(timeout=10), 2)
        self.assertFalse((self.root / "copy").exists())
        self.assertTrue((tree / "b.bin").exists())

    def test_cancelled_move_keeps_the_source(self):
        other = Path(tempfile.mkdtemp(prefix="luxcopy-shm-", dir="/dev/shm"))   # another file system
        self.addCleanup(lambda: subprocess.run(["rm", "-rf", str(other)]))
        src = self.big("in.bin", 3)
        proc = self.slow_copy(src, other / "out.bin", extra=("--move",))
        self.wait_state({RUN})
        os.kill(proc.pid, signal.SIGTERM)
        self.assertEqual(proc.wait(timeout=10), 2)
        self.assertTrue(src.exists())
        self.assertFalse((other / "out.bin").exists())
        result = self.run_copy("--move", src, other / "out.bin")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertFalse(src.exists())
        self.assertEqual((other / "out.bin").stat().st_size, 3 << 20)


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
