#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
import contextlib
import importlib.machinery
import importlib.util
import io
import json
import os
from pathlib import Path
import signal
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch

loader = importlib.machinery.SourceFileLoader('wrapper', str(Path(__file__).with_name('catshark-lpac')))
spec = importlib.util.spec_from_loader(loader.name, loader)
w = importlib.util.module_from_spec(spec)
loader.exec_module(w)
SECRET = 'secret-profile-identifier'


def response(data):
    return json.dumps({'type': 'lpa', 'payload': {'code': 0, 'data': data}}).encode()


class FakeSystem:
    def __init__(self, state=b'active'):
        self.current = state
        self.actions = []
        self.raw = response([{'iccid': SECRET}])
        self.error = None
        self.failure = None
        self.env = None
        self.code = 0
        self.stderr = b''
        self.checks = 0

    @contextlib.contextmanager
    def lock(self):
        self.actions.append('lock')
        try:
            yield
        finally:
            self.actions.append('unlock')

    def check_clients(self):
        self.checks += 1
        if self.failure == 'client':
            raise w.ProbeError('busy')

    def state(self, cleanup=False):
        self.actions.append(('state', cleanup))
        return self.current

    def service(self, action, cleanup=False):
        self.actions.append((action, cleanup))
        if self.failure == action:
            raise w.ProbeError('service failure')
        self.current = b'active' if action == 'start' else b'inactive'

    def run(self, argv, env=None, cleanup=False):
        self.actions.append(tuple(argv))
        self.env = env
        if self.error:
            raise self.error
        return self.code, self.raw, self.stderr


class WrapperTests(unittest.TestCase):
    def setUp(self):
        self.root = patch.object(w.os, 'geteuid', return_value=0)
        self.root.start()
        self.addCleanup(self.root.stop)
        self.environ = patch.dict(w.os.environ, {}, clear=True)
        self.environ.start()
        self.addCleanup(self.environ.stop)

    def test_profiles_redacted_and_service_restored(self):
        system = FakeSystem()
        self.assertEqual(w.probe('profiles', system=system), {'profiles': 1})
        self.assertEqual(system.current, b'active')
        self.assertIn(('stop', False), system.actions)
        self.assertIn(('start', True), system.actions)
        self.assertEqual(system.actions[-1], 'unlock')
        self.assertEqual(system.checks, 2)
        self.assertEqual(system.env['LPAC_APDU'], 'catshark')
        self.assertEqual(system.env['LPAC_HTTP_SSL_VERIFY'], '1')

    def test_eid_length_only(self):
        system = FakeSystem()
        system.raw = response({'eidValue': '8' * 32, 'other': SECRET})
        self.assertEqual(w.probe('chip-info', system=system), {'eid_bytes': 16})
        self.assertIn(('/usr/bin/lpac', 'chip', 'info'), system.actions)

    def test_inactive_ofono_preserved(self):
        system = FakeSystem(b'inactive')
        w.probe('profiles', system=system)
        self.assertNotIn(('stop', False), system.actions)
        self.assertNotIn(('start', True), system.actions)
        self.assertEqual(system.current, b'inactive')

    def test_no_root_no_service_change(self):
        system = FakeSystem()
        with patch.object(w.os, 'geteuid', return_value=1000), self.assertRaises(w.ProbeError):
            w.probe('profiles', system=system)
        self.assertEqual(system.actions, [])

    def test_concurrent_client_no_service_change(self):
        system = FakeSystem()
        system.failure = 'client'
        with self.assertRaises(w.ProbeError):
            w.probe('profiles', system=system)
        self.assertNotIn(('stop', False), system.actions)

    def test_stop_failure_still_restores(self):
        system = FakeSystem()
        system.failure = 'stop'
        with self.assertRaises(w.ProbeError):
            w.probe('profiles', system=system)
        self.assertIn(('start', True), system.actions)

    def test_child_failure_restores(self):
        system = FakeSystem()
        system.code = 1
        with self.assertRaises(w.ProbeError):
            w.probe('profiles', system=system)
        self.assertEqual(system.current, b'active')

    def test_timeout_restores(self):
        system = FakeSystem()
        system.error = subprocess.TimeoutExpired('lpac', 60, output=SECRET)
        with self.assertRaises(subprocess.TimeoutExpired):
            w.probe('profiles', system=system)
        self.assertEqual(system.current, b'active')

    def test_signals_restore_state_and_handlers(self):
        for sig in (signal.SIGINT, signal.SIGTERM):
            with self.subTest(sig=sig):
                system = FakeSystem()
                system.error = w.Interrupted(sig)
                previous = signal.getsignal(sig)
                with self.assertRaises(w.Interrupted):
                    w.probe('profiles', system=system)
                self.assertEqual(system.current, b'active')
                self.assertEqual(signal.getsignal(sig), previous)

    def test_installed_signal_handler_and_cleanup_ignore_second_signal(self):
        system = FakeSystem()
        original_service = system.service
        def run(argv, env=None, cleanup=False):
            signal.raise_signal(signal.SIGTERM)
        def service(action, cleanup=False):
            if cleanup:
                signal.raise_signal(signal.SIGTERM)
            original_service(action, cleanup)
        system.run = run
        system.service = service
        with self.assertRaises(w.Interrupted):
            w.probe('profiles', system=system)
        self.assertEqual(system.current, b'active')

    def test_restore_failure_is_failure(self):
        system = FakeSystem()
        system.failure = 'start'
        with self.assertRaises(w.ProbeError):
            w.probe('profiles', system=system)

    def test_malformed_result_restores(self):
        for raw in (b'not json ' + SECRET.encode(), response({}),
                    response([SECRET]), response(None),
                    b'{"type":"lpa","payload":{"code":false,"data":[]}}'):
            system = FakeSystem()
            system.raw = raw
            with self.subTest(raw=raw), self.assertRaises(w.ProbeError):
                w.probe('profiles', system=system)
            self.assertEqual(system.current, b'active')

    def test_invalid_eids(self):
        for eid in ('1' * 31, 'A' * 32, '\u0661' * 32, None, [], SECRET):
            with self.subTest(eid=eid), self.assertRaises(w.ProbeError):
                w.sanitized_output('chip-info', response({'eidValue': eid}))

    def test_p2_bounds_and_terminal_capability_opt_in(self):
        for value in ('-1', '0', '255'):
            system = FakeSystem()
            with patch.dict(w.os.environ, {'LPAC_CATSHARK_P2': value,
                                         'LPAC_CATSHARK_TERMINAL_CAPABILITY': '1',
                                         'LPAC_APDU_DEBUG': '1', 'LPAC_HTTP_SSL_VERIFY': '0'}):
                w.probe('profiles', system=system)
            self.assertEqual(system.env['LPAC_CATSHARK_P2'], value)
            self.assertEqual(system.env['LPAC_CATSHARK_TERMINAL_CAPABILITY'], '0')
            self.assertNotIn('LPAC_APDU_DEBUG', system.env)
        system = FakeSystem()
        w.probe('profiles', terminal_capability=True, system=system)
        self.assertEqual(system.env['LPAC_CATSHARK_TERMINAL_CAPABILITY'], '1')
        for value in ('-2', '256', SECRET):
            with patch.dict(w.os.environ, {'LPAC_CATSHARK_P2': value}), self.assertRaises(w.ProbeError):
                w.probe('profiles', system=FakeSystem())

    def test_split_select_is_explicit_and_defaults_off(self):
        for inherited in ('0', '1'):
            system = FakeSystem()
            with patch.dict(w.os.environ, {'LPAC_CATSHARK_SPLIT_SELECT': inherited}):
                w.probe('profiles', system=system)
            self.assertEqual(system.env['LPAC_CATSHARK_SPLIT_SELECT'], '0')
        system = FakeSystem()
        w.probe('profiles', False, system, split_select=True)
        self.assertEqual(system.env['LPAC_CATSHARK_SPLIT_SELECT'], '1')
        self.assertEqual(system.env['LPAC_CATSHARK_TERMINAL_CAPABILITY'], '0')

    def test_split_select_cli_forwards_option(self):
        with patch.object(w, 'probe', return_value={'profiles': 0}) as probe:
            with contextlib.redirect_stdout(io.StringIO()):
                self.assertEqual(w.main(['--split-select', 'profiles']), 0)
            probe.assert_called_once_with('profiles', False, split_select=True)

    def test_split_select_conflicts_before_any_service_changes(self):
        system = FakeSystem()
        with self.assertRaises(w.ProbeError):
            w.probe('profiles', True, system, split_select=True)
        self.assertEqual(system.actions, [])
        with patch.object(w, 'probe') as probe:
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                w.main(['--split-select', '--terminal-capability', 'profiles'])
            probe.assert_not_called()

    def test_basic_eid_mapping_and_redacted_output(self):
        system = FakeSystem()
        system.raw = b'{"eid_bytes":16}'
        self.assertEqual(w.probe('basic-eid', system=system), {'eid_bytes': 16})
        self.assertIn(('/usr/bin/lpac', 'driver', 'apdu', 'basic-eid'), system.actions)
        self.assertEqual(system.current, b'active')
        self.assertEqual(system.env['LPAC_CATSHARK_SPLIT_SELECT'], '0')
        self.assertEqual(system.env['LPAC_CATSHARK_TERMINAL_CAPABILITY'], '0')

    def test_basic_eid_strict_success_schema(self):
        for data in ({'eid_bytes': True}, {'eid_bytes': 16.0}, {'eid_bytes': 15},
                     {'eid_bytes': '16'}, {'eid_bytes': 16, 'eidValue': SECRET},
                     {'eid_bytes': 16, 'extra': None}, {}, [], None,
                     {'payload': {'code': 0, 'data': {'eid_bytes': 16}}}):
            with self.subTest(data=data), self.assertRaises(w.ProbeError) as error:
                w.sanitized_output('basic-eid', json.dumps(data).encode())
            self.assertNotIn(SECRET, str(error.exception))

    def test_basic_eid_conflicts_before_side_effects(self):
        for flag in ('terminal_capability', 'split_select'):
            system = FakeSystem()
            with self.assertRaises(w.ProbeError):
                w.probe('basic-eid', system=system, **{flag: True})
            self.assertEqual(system.actions, [])
            cli_flag = '--' + flag.replace('_', '-')
            with patch.object(w, 'probe') as probe:
                with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                    w.main([cli_flag, 'basic-eid'])
                probe.assert_not_called()

    def test_basic_eid_failure_diagnostic_overrides_exit_zero(self):
        system = FakeSystem()
        system.raw = b'{"eid_bytes":16}'
        system.stderr = b'catshark: basic eid failed\n'
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(w.ProbeError):
            w.probe('basic-eid', system=system)
        self.assertEqual(system.current, b'active')

    def test_basic_eid_cli_is_allowed(self):
        output = io.StringIO()
        with patch.object(w, 'probe', return_value={'eid_bytes': 16}) as probe:
            with contextlib.redirect_stdout(output):
                self.assertEqual(w.main(['basic-eid']), 0)
            probe.assert_called_once_with('basic-eid', False, split_select=False)
        self.assertEqual(json.loads(output.getvalue()), {'eid_bytes': 16})

    def test_cli_redacts_exception_and_only_allows_queries(self):
        for error in (OSError(SECRET), w.ProbeError(SECRET), subprocess.TimeoutExpired(SECRET, 60)):
            err = io.StringIO()
            with patch.object(w, 'probe', side_effect=error), contextlib.redirect_stderr(err):
                self.assertEqual(w.main(['profiles']), 1)
            self.assertNotIn(SECRET, err.getvalue())
        for command in ('download', 'enable', 'delete', 'purge'):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                w.main([command])

    def test_child_killed_on_timeout_or_interrupt(self):
        for error in (subprocess.TimeoutExpired('lpac', 60), w.Interrupted(signal.SIGTERM)):
            child = Mock(pid=123456)
            child.communicate.side_effect = error
            with patch.object(w.subprocess, 'Popen', return_value=child), patch.object(w.os, 'killpg') as kill:
                with self.assertRaises(type(error)):
                    w.System().run(['/usr/bin/lpac'])
                kill.assert_called_once_with(123456, signal.SIGTERM)
                child.wait.assert_called_once_with(timeout=3)

    def test_diagnostics_allowlist_and_redaction(self):
        lines = ['catshark: open slot=1 p2=-1', 'catshark: open slot=1 p2=255',
                 'catshark: response=105 radio_error=17',
                 'catshark: terminal capability sw=9000', 'catshark: operation timeout',
                 'catshark: split allocation channel=1', 'catshark: split select sw=6A82',
                 'catshark: basic eid sw=9000']
        rejected = [SECRET, 'catshark: open slot=1 p2=256',
                    'catshark: response=105 radio_error=17 ' + SECRET,
                    'catshark: terminal capability sw=9000 ' + SECRET,
                    'catshark: unknown ' + SECRET, 'catshark: open slot=2 p2=0',
                    'catshark: split allocation channel=1 ' + SECRET,
                    'catshark: split select sw=9000 ' + SECRET,
                    'catshark: split allocation channel=-1', 'catshark: split select sw=900',
                    'catshark: basic eid sw=9000 ' + SECRET, 'catshark: basic eid sw=90']
        output = io.StringIO()
        with contextlib.redirect_stderr(output):
            self.assertFalse(w.driver_diagnostics(('\n'.join(lines + rejected) + '\n').encode()))
        self.assertEqual(output.getvalue().splitlines(), lines)

    def test_cleanup_diagnostics_fail_even_on_successful_child_exit(self):
        for diagnostic in ('catshark: channel cleanup unavailable after transport failure',
                           'catshark: channel close failed', 'catshark: split select failed'):
            system = FakeSystem()
            system.stderr = diagnostic.encode()
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(w.ProbeError):
                w.probe('profiles', system=system)
            self.assertEqual(system.current, b'active')

    def test_unresponsive_child_killed_after_grace_period(self):
        child = Mock(pid=123456)
        child.communicate.side_effect = subprocess.TimeoutExpired('lpac', 60)
        child.wait.side_effect = [subprocess.TimeoutExpired('lpac', 3), 0]
        with patch.object(w.subprocess, 'Popen', return_value=child), patch.object(w.os, 'killpg') as kill:
            with self.assertRaises(subprocess.TimeoutExpired):
                w.System().run(['/usr/bin/lpac'])
            self.assertEqual(kill.call_args_list, [unittest.mock.call(123456, signal.SIGTERM),
                                                 unittest.mock.call(123456, signal.SIGKILL)])
            self.assertEqual(child.wait.call_args_list, [unittest.mock.call(timeout=3),
                                                        unittest.mock.call(timeout=3)])

    def test_proc_client_identification_and_self_exclusion(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            proc = root / '123456'
            proc.mkdir()
            (proc / 'exe').symlink_to('/usr/bin/python3')
            (proc / 'cmdline').write_bytes(b'python3\0/usr/bin/catshark-lpac\0profiles\0')
            with patch.object(w, 'Path', return_value=root), self.assertRaises(w.ProbeError):
                w.System().check_clients()
            with patch.object(w, 'Path', return_value=root), patch.object(w.os, 'getpid', return_value=123456):
                w.System().check_clients()

    def test_proc_sudo_parent_is_not_a_client(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            proc = root / '123456'
            proc.mkdir()
            (proc / 'exe').symlink_to('/usr/bin/sudo')
            (proc / 'cmdline').write_bytes(b'sudo\0/usr/bin/catshark-lpac\0profiles\0')
            with patch.object(w, 'Path', return_value=root):
                w.System().check_clients()

    def test_proc_actual_lpac_executable_is_a_client(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            proc = root / '123456'
            proc.mkdir()
            (proc / 'exe').symlink_to('/usr/bin/lpac')
            (proc / 'cmdline').write_bytes(b'custom-argv0\0profile\0list\0')
            with patch.object(w, 'Path', return_value=root), self.assertRaises(w.ProbeError):
                w.System().check_clients()

    def test_proc_argv0_client_is_detected(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            proc = root / '123456'
            proc.mkdir()
            (proc / 'exe').symlink_to('/usr/bin/unknown')
            (proc / 'cmdline').write_bytes(b'/usr/bin/catshark-lpa-dev\0listen\0')
            with patch.object(w, 'Path', return_value=root), self.assertRaises(w.ProbeError):
                w.System().check_clients()

    def test_lock_contention(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / 'lock'
            real_open = os.open
            with patch.object(w.os, 'open', side_effect=lambda name, flags, mode: real_open(path, flags, mode)):
                with w.System().lock():
                    with self.assertRaises(w.ProbeError):
                        with w.System().lock():
                            self.fail('lock accepted a concurrent owner')


if __name__ == '__main__':
    unittest.main()
