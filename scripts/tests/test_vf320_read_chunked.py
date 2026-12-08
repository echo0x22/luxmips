"""Bounded HCRTOS dd/cat reads, including NSH tail padding and stale output."""
import importlib.util
from pathlib import Path
import time
import unittest
from unittest import mock

spec = importlib.util.spec_from_file_location(
    'vf320_chunked_read', Path(__file__).resolve().parents[1] / 'vf320sh.py')
vf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(vf)


class ChunkTransport:
    name = 'telnet'

    def __init__(self, data, fault=None):
        self.data, self.fault = data, fault
        self.reply = [b'old banner\r\nvf320> ']
        self.commands, self.dds = [], []
        self.scratch = b''
        self.closed = False

    def send_bounded(self, command, timeout):
        assert timeout > 0
        self.commands.append(command)
        if command.startswith(b'echo __VF320_SYNC_'):
            self.reply.append(command[5:].rstrip(b'\n') + b'\r\nvf320> ')
        elif command.startswith(b'dd '):
            args = dict(part.split(b'=', 1) for part in command.rstrip(b'\r').split()[1:])
            self.dds.append(args)
            bs, skip, count = (int(args[k]) for k in (b'bs', b'skip', b'count'))
            if self.fault == 'dd_error' and len(self.dds) == 2:
                self.reply.append(b'dd: open failed: 5\r\n\r\nvf320> ')
                return
            part = self.data[bs * skip:bs * (skip + count)]
            # Actual NSH dd pads the last partial sector and truncates output.
            padded = part + b'\0' * ((-len(part)) % bs)
            self.scratch = self.scratch + padded if self.fault == 'stale_scratch' else padded
            stats = b'65536 bytes copied, 19 msec, 3449 KB/s\n' if self.fault == 'stats' else b''
            # Live NSH statistics end with LF directly followed by the prompt.
            self.reply.append(stats + b'vf320> ')
            if self.fault == 'late_dd':
                self.reply.append(b'stale-framing')
        elif command.startswith(b'cat '):
            frame = self.scratch + b'\r\nvf320> '
            if self.fault == 'cat_short' and len(self.dds) == 2:
                frame = frame[:-4]
            self.reply.extend(frame[i:i+101] for i in range(0, len(frame), 101))
        elif command.startswith(b'rm '):
            body = b'rm: failed' if self.fault == 'cleanup' else b'ok'
            self.reply.append(body + b'\r\n\r\nvf320> ')
        else:
            raise AssertionError(command)

    def recv(self, timeout=0.2):
        if self.reply:
            return self.reply.pop(0)
        time.sleep(min(timeout, 0.0001))
        return b''

    def close(self):
        self.closed = True


class ChunkedReadTests(unittest.TestCase):
    def test_real_cat_framing_binary_and_exact_unaligned_tail(self):
        data = bytes(range(256)) * 512 + b'\xff'
        transport = ChunkTransport(data)
        self.assertEqual(vf.hcrtos_read_file_chunked(
            transport, '/media/sda1/vmlinux.uImage', len(data), timeout=3), data)
        self.assertEqual(len(transport.dds), 3)
        self.assertEqual([int(d[b'bs']) for d in transport.dds], [4096, 4096, 1])
        self.assertEqual(int(transport.dds[-1][b'skip']), 131072)
        self.assertEqual(int(transport.dds[-1][b'count']), 1)
        self.assertEqual(len({d[b'of'] for d in transport.dds}), 1)
        scratch = transport.dds[0][b'of']
        self.assertRegex(scratch, rb'^/tmp/vf320-read-[0-9a-f]{24}\.bin$')
        self.assertEqual(transport.commands[-1], b'rm ' + scratch + b'\r')
        self.assertFalse(transport.closed)

    def test_dd_statistics_are_not_mistaken_for_an_error(self):
        transport = ChunkTransport(b'abc', 'stats')
        self.assertEqual(vf.hcrtos_read_file_chunked(
            transport, '/tmp/source', 3, timeout=1), b'abc')

    def test_second_dd_failure_aborts_without_cat_cleanup_or_retry(self):
        transport = ChunkTransport(b'abcdefgh', 'dd_error')
        with self.assertRaises(vf.HcrtosChunkedReadError) as caught:
            vf.hcrtos_read_file_chunked(transport, '/tmp/source', 8, chunk_bytes=4, timeout=1)
        self.assertEqual(caught.exception.completed_size, 4)
        self.assertEqual(caught.exception.partial_data, b'abcd')
        self.assertEqual(caught.exception.remote_path, '/tmp/source')
        self.assertEqual(len(transport.dds), 2)
        self.assertTrue(transport.commands[-1].startswith(b'dd '))
        self.assertTrue(transport.closed)

    def test_stale_dd_framing_never_sends_cat(self):
        transport = ChunkTransport(b'abcd', 'late_dd')
        with self.assertRaisesRegex(vf.HcrtosChunkedReadError, 'extra|stale'):
            vf.hcrtos_read_file_chunked(transport, '/tmp/source', 4, timeout=1)
        self.assertFalse(any(c.startswith(b'cat ') for c in transport.commands))
        self.assertTrue(transport.closed)

    def test_nontruncated_scratch_is_rejected_by_exact_cat_frame(self):
        transport = ChunkTransport(b'abcdefgh', 'stale_scratch')
        with self.assertRaises(vf.HcrtosChunkedReadError) as caught:
            vf.hcrtos_read_file_chunked(transport, '/tmp/source', 8, chunk_bytes=4, timeout=1)
        self.assertEqual(caught.exception.completed_size, 4)
        self.assertEqual(len(transport.dds), 2)
        self.assertTrue(transport.closed)

    def test_second_cat_timeout_keeps_offset_and_never_retries(self):
        transport = ChunkTransport(b'abcdefgh', 'cat_short')
        with self.assertRaises(vf.HcrtosChunkedReadError) as caught:
            vf.hcrtos_read_file_chunked(transport, '/tmp/source', 8, chunk_bytes=4,
                                       timeout=1, chunk_timeout=0.02)
        self.assertEqual(caught.exception.completed_size, 4)
        self.assertTrue(caught.exception.partial_data.startswith(b'abcdefgh'))
        self.assertTrue(transport.commands[-1].startswith(b'cat '))
        self.assertTrue(transport.closed)

    def test_cleanup_failure_is_not_success(self):
        transport = ChunkTransport(b'abcd', 'cleanup')
        with self.assertRaises(vf.HcrtosChunkedReadError) as caught:
            vf.hcrtos_read_file_chunked(transport, '/tmp/source', 4, timeout=1)
        self.assertEqual(caught.exception.completed_size, 4)
        self.assertTrue(transport.closed)

    def test_total_deadline_expiring_after_first_chunk_never_starts_second(self):
        transport = ChunkTransport(b'abcdefgh')
        clock = [0.0]
        original = vf.hcrtos_read_file

        def advance_after_frame(*args, **kwargs):
            result = original(*args, **kwargs)
            clock[0] = 2.0
            return result

        with mock.patch.object(vf.time, 'monotonic', side_effect=lambda: clock[0]), \
                mock.patch.object(vf, 'hcrtos_read_file', side_effect=advance_after_frame):
            with self.assertRaisesRegex(vf.HcrtosChunkedReadError, 'total deadline') as caught:
                vf.hcrtos_read_file_chunked(transport, '/tmp/source', 8,
                                           chunk_bytes=4, timeout=1)
        self.assertEqual(caught.exception.completed_size, 4)
        self.assertEqual(len(transport.dds), 1)
        self.assertTrue(transport.closed)

    def test_empty_read_uses_existing_exact_reader_without_dd_or_rm(self):
        transport = ChunkTransport(b'')
        self.assertEqual(vf.hcrtos_read_file_chunked(
            transport, '/tmp/empty', 0, timeout=1), b'')
        self.assertEqual(transport.dds, [])
        self.assertEqual(transport.commands[-1], b'cat /tmp/empty\r')
        self.assertFalse(transport.closed)

    def test_operator_interrupt_closes_without_cleanup_or_retry(self):
        transport = ChunkTransport(b'abcd')
        with mock.patch.object(vf, 'hcrtos_read_file', side_effect=KeyboardInterrupt):
            with self.assertRaises(KeyboardInterrupt):
                vf.hcrtos_read_file_chunked(transport, '/tmp/source', 4, timeout=1)
        self.assertTrue(transport.closed)
        self.assertEqual(len(transport.dds), 1)
        self.assertTrue(transport.commands[-1].startswith(b'dd '))

    def test_invalid_arguments_do_not_touch_transport(self):
        cases = [dict(remote_path='relative'), dict(remote_path='/tmp/a;reboot'),
                 dict(expected_size=True), dict(expected_size=-1),
                 dict(expected_size=32*1024*1024+1), dict(chunk_bytes=True),
                 dict(chunk_bytes=0), dict(chunk_bytes=65537), dict(chunk_bytes=2.5),
                 dict(timeout=float('nan')), dict(timeout=0), dict(timeout=True),
                 dict(chunk_timeout=float('inf')), dict(chunk_timeout=-1)]
        for case in cases:
            with self.subTest(case=case):
                transport = ChunkTransport(b'')
                args = dict(remote_path='/tmp/source', expected_size=1, timeout=1)
                args.update(case)
                with self.assertRaises(ValueError):
                    vf.hcrtos_read_file_chunked(transport, **args)
                self.assertEqual(transport.commands, [])
                self.assertFalse(transport.closed)


if __name__ == '__main__':
    unittest.main(verbosity=2)
