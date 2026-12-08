"""Passive UART follows one stable by-id link; fixtures never open a TTY."""
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest import mock

spec = importlib.util.spec_from_file_location(
    'vf320_uart_follow', Path(__file__).resolve().parents[1] / 'vf320sh.py')
vf = importlib.util.module_from_spec(spec)
spec.loader.exec_module(vf)


class FollowTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.ids = self.root / 'by-id'
        self.ids.mkdir()
        self.nodes = [self.root / f'ttyUSB{i}' for i in range(3)]
        for node in self.nodes:
            node.touch()
        self.alias = self.ids / 'usb-FTDI_same_serial-if00-port0'
        self.alias.symlink_to(self.nodes[0])
        self.now = 0.0
        self.actions = []
        self.log = mock.Mock()
        self.output = []
        fixture = self

        class FakeUart(vf.UartTransport):
            def __init__(self):
                super().__init__(str(fixture.nodes[0]))
                self._fd = 12345
                self.open_stat = os.stat(self.port)
                self.opens = []
                self.closes = 0
                self.errors = []
                self.receives = []
                self.hangups = []

            def connect(self):
                self.opens.append(self.port)
                if self.errors:
                    raise self.errors.pop(0)
                self.open_stat = os.stat(self.port)
                self._fd = 12345

            def recv(self, timeout=0.3):
                fixture.advance(timeout)
                if self.receives:
                    return self.receives.pop(0)
                return b''

            def close(self):
                self.closes += 1
                self._fd = None

            def is_disconnected(self):
                return self.hangups.pop(0) if self.hangups else False

            def send(self, data):
                raise AssertionError('passive listener sent bytes')

            def reset_pulse(self, **kwargs):
                raise AssertionError('passive listener reset UART')

        self.uart = FakeUart()

    def advance(self, seconds):
        self.now += seconds
        while self.actions and self.actions[0][0] <= self.now:
            _, callback = self.actions.pop(0)
            callback()

    def point_to(self, node):
        self.alias.unlink(missing_ok=True)
        if node is not None:
            self.alias.symlink_to(node)

    def run_follow(self, duration=1.5, owners=()):
        with mock.patch.object(vf, 'UART_BY_ID_DIR', str(self.ids)), \
                mock.patch.object(vf.stat, 'S_ISCHR', return_value=True), \
                mock.patch.object(vf.os, 'fstat', side_effect=lambda fd: self.uart.open_stat), \
                mock.patch.object(vf.time, 'monotonic', side_effect=lambda: self.now), \
                mock.patch.object(vf.time, 'sleep', side_effect=self.advance), \
                mock.patch.object(vf, 'tty_owners', return_value=list(owners)), \
                contextlib.redirect_stderr(io.StringIO()):
            return vf.agent_listen_follow_uart(self.uart, duration, self.log, self.output.append)

    def test_idle_does_not_reopen_or_extend_deadline(self):
        self.run_follow(1)
        self.assertEqual(self.uart.opens, [])
        self.assertEqual(self.uart.closes, 0)
        self.assertEqual(self.output, [])
        self.assertAlmostEqual(self.now, 1)

    def test_changed_resolved_by_id_reconnects_despite_silent_old_fd(self):
        self.actions = [(0.3, lambda: self.point_to(self.nodes[1]))]
        self.uart.receives = [b'old boot\n', b'new boot\n']
        self.run_follow(1)
        self.assertEqual(self.uart.opens, [str(self.alias)])
        self.assertEqual(self.uart.closes, 1)
        self.assertEqual(b''.join(self.output), b'old boot\nnew boot\n')
        self.assertAlmostEqual(self.now, 1)

    def test_absent_then_reappearing_alias_keeps_same_adapter(self):
        other = self.ids / 'usb-FTDI_different_serial-if00-port0'
        other.symlink_to(self.nodes[2])
        self.actions = [(0.3, lambda: self.point_to(None)),
                        (0.8, lambda: self.point_to(self.nodes[1]))]
        self.run_follow(1.3)
        self.assertEqual(self.uart.opens, [str(self.alias)])
        self.assertNotIn(str(other), self.uart.opens)
        self.assertAlmostEqual(self.now, 1.3)

    def test_same_name_node_replaced_detects_inode_change(self):
        def replace_node():
            old = self.nodes[0]
            old.rename(self.root / 'old-node')
            old.touch()
        self.actions = [(0.3, replace_node)]
        self.run_follow(0.8)
        self.assertEqual(self.uart.opens, [str(self.alias)])

    def test_real_disconnect_reopens_same_alias_and_idle_does_not(self):
        self.uart.receives = [None, b'recovered\n']
        self.run_follow(1)
        self.assertEqual(self.uart.opens, [str(self.alias)])
        self.assertEqual(self.output, [b'recovered\n'])

    def test_reconnect_failures_stop_at_original_deadline(self):
        self.uart.receives = [None]
        self.uart.errors = [OSError('device unavailable')] * 20
        self.run_follow(0.9)
        self.assertGreater(len(self.uart.opens), 0)
        self.assertLess(len(self.uart.opens), 10)
        self.assertEqual(set(self.uart.opens), {str(self.alias)})
        self.assertLessEqual(self.now, 0.9 + 1e-9)
        self.assertIsNone(self.uart._fd)

    def test_kernel_hangup_detected_while_alias_still_resolves_old_node(self):
        self.uart.hangups = [True]
        self.run_follow(0.7)
        self.assertEqual(self.uart.opens, [str(self.alias)])
        self.assertEqual(self.uart.closes, 1)

    def test_reconnect_never_opens_while_other_process_owns_uart(self):
        self.uart.receives = [None]
        self.run_follow(0.9, owners=[(4321, 'other listener')])
        self.assertEqual(self.uart.opens, [])
        self.assertAlmostEqual(self.now, 0.9)

    def test_retarget_during_open_closes_mismatched_fd_and_retries_pinned_alias(self):
        self.actions = [(0.3, lambda: self.point_to(self.nodes[1]))]
        connect = self.uart.connect

        def raced_connect():
            connect()
            if len(self.uart.opens) == 1:
                self.point_to(self.nodes[2])

        with mock.patch.object(self.uart, 'connect', side_effect=raced_connect):
            self.run_follow(1.1)
        self.assertEqual(self.uart.opens, [str(self.alias), str(self.alias)])
        self.assertEqual(self.uart.closes, 2)
        self.assertAlmostEqual(self.now, 1.1)

    def test_batch_flag_routes_only_to_passive_follower(self):
        args = SimpleNamespace(reset=False, listen=1, follow_reenumeration=True)
        with mock.patch.object(vf, 'agent_listen_follow_uart') as follow, \
                contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(vf.run_agent_batch(self.uart, args, self.log), 0)
        follow.assert_called_once()
        self.assertEqual(follow.call_args.args[:3], (self.uart, 1, self.log))

    def test_transport_poll_only_reports_hangup_error_flags(self):
        uart = vf.UartTransport()
        uart._fd = 12345
        poller = mock.Mock()
        with mock.patch.object(vf.select, 'poll', return_value=poller):
            for flags, expected in ((0, False), (vf.select.POLLIN, False),
                                    (vf.select.POLLHUP, True), (vf.select.POLLERR, True),
                                    (vf.select.POLLNVAL, True)):
                poller.poll.return_value = [(12345, flags)]
                self.assertEqual(uart.is_disconnected(), expected)
                poller.poll.assert_called_with(0)
        uart._fd = None
        self.assertTrue(uart.is_disconnected())

    def test_missing_identity_refuses_automatic_port_guessing(self):
        self.alias.unlink()
        with self.assertRaisesRegex(ValueError, 'by-id'):
            self.run_follow()
        self.assertEqual(self.uart.opens, [])

    def test_ambiguous_alias_requires_explicit_by_id(self):
        (self.ids / 'second-alias').symlink_to(self.nodes[0])
        with self.assertRaisesRegex(ValueError, 'by-id|ambiguous'):
            self.run_follow()
        self.uart.port = str(self.alias)
        self.run_follow(0.2)
        self.assertEqual(self.uart.opens, [])

    def test_cli_rejects_active_actions_or_missing_uart_listen_before_open(self):
        cases = [[], ['--listen', '1'], ['--uart'],
                 ['--uart', '--listen', '1', '--reset'],
                 ['--uart', '--listen', '1', '--exec', 'uname'],
                 ['--uart', '--listen', '1', '--tx-hex', '0d'],
                 ['--uart', '--listen', '-1']]
        for args in cases:
            with self.subTest(args=args), \
                    mock.patch.object(vf.sys, 'argv', ['vf320sh', '--follow-reenumeration', *args]), \
                    mock.patch.object(vf, 'connect_transport') as connect, \
                    contextlib.redirect_stderr(io.StringIO()):
                with self.assertRaises(SystemExit) as raised:
                    vf.main()
                self.assertEqual(raised.exception.code, 2)
                connect.assert_not_called()


if __name__ == '__main__':
    unittest.main(verbosity=2)
