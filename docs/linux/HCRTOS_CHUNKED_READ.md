# Bounded HCRTOS file reads — 2026-11-16

The existing single `cat` read lost framing during a large kernel read. The
shared `scripts/vf320sh.py` now provides `hcrtos_read_file_chunked()` for known-size
files or read-only block inputs, using that same tested transport and exact
binary reader. No new transport or device-opening code was added.

```python
data = vf320sh.hcrtos_read_file_chunked(
    transport, "/media/sda1/vmlinux.uImage", expected_size,
    chunk_bytes=65536, timeout=600.0, chunk_timeout=30.0,
)
if hashlib.sha256(data).hexdigest() != expected_sha256:
    raise RuntimeError("Remote content differs from the pinned artifact")
```

The caller owns connection setup and a trusted whole-file size/digest. This
function never selects an OS, reboots, uploads firmware or writes persistent
storage. It only writes a random `/tmp/vf320-read-<24 hex digits>.bin` scratch
file, removing it after successful completion. `transport` must be a bounded
Telnet transport from `vf320sh`; all calls hold its existing reentrant lock.

The exact SDK `nsh_ddcmd.c` opens its output with `O_TRUNC`, but pads the last
partial input sector with zeros. Each chunk therefore uses
`bs=gcd(offset, length, 4096)`, `skip=offset/bs`, `count=length/bs`. This avoids
padding when the caller's advertised source size is correct. The scratch file
then goes through existing `hcrtos_read_file()` framing, which catches stale
long files, short reads, invalid trailers and surplus bytes. NSH's skip is
linear; a small final divisor can be slower, and the caller may explicitly
raise `chunk_timeout`. Each command/read gets at most that duration, within the
whole-operation `timeout` budget.

The vsh adapter discards dd's return status. The helper accepts only an empty
clean dd response or the exact optional NSH statistics line, then requires the
binary frame. Text replies accept LF, CRLF or an empty bare prompt: the first
live invocation exposed NSH's LF statistics line, which the original helper
incorrectly required to end in CRLF. The exact live LF reply now reproduces the
old failure in the test fixture and passes with the correction. Binary `cat`
framing remains unchanged. This does not replace the trusted content digest: dd could pad an
unexpectedly shortened source, and another process could change it between
chunks. Successful framing is never reported as firmware-integrity proof.

Any command/framing/deadline/cleanup failure closes the transport without retry
or further cleanup commands. `HcrtosChunkedReadError` includes `remote_path`,
`expected_size`, `completed_size`, `scratch_path` and `partial_data`. The prefix
is diagnostic only, possibly including an incomplete frame/trailer; it must not
be published as a validated file. Operator interruption also closes immediately.
The zero-size case delegates to the existing exact reader without creating a
scratch file. Invalid arguments fail before sending commands.

Host-only validation: all20 focused read cases pass (11 chunk cases plus9
existing binary-framing cases), and Python compilation passes. Tests execute
the real framing reader against fake transport/syscalls; no device was touched.
They cover unaligned final bytes and dd padding, successful cleanup, stale
scratch/trailing output, dd error, shortened frame, timeout, interruption,
cleanup failure, total deadline, zero length and input validation.

```sh
python3 -m unittest discover -s scripts/tests -p 'test_vf320_read*.py' -v
python3 -m py_compile scripts/vf320sh.py scripts/tests/test_vf320_read_chunked.py
```
