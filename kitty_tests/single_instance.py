#!/usr/bin/env python
# License: GPL v3 Copyright: 2026, Kovid Goyal <kovid at kovidgoyal.net>

import json
import os
import select
import socket
import subprocess
import sys
from contextlib import ExitStack, closing, contextmanager
from pathlib import Path
from tempfile import TemporaryDirectory

from kitty.constants import kitty_console_exe, kitty_exe

from .base import BaseTest


def accept(server: socket.socket) -> socket.socket:
    if sys.platform != 'win32':
        return server.accept()[0]
    # Python does not know the addresses of AF_UNIX sockets on Windows
    import ctypes
    import select

    if not select.select([server], [], [], server.gettimeout())[0]:
        raise TimeoutError('Timed out waiting for a connection')
    ws2 = ctypes.windll.ws2_32
    ws2.accept.restype = ctypes.c_size_t
    ws2.accept.argtypes = ctypes.c_size_t, ctypes.c_void_p, ctypes.c_void_p
    s = ws2.accept(server.fileno(), None, None)
    if s == ctypes.c_size_t(-1).value:
        raise OSError(f'accept() failed with error: {ws2.WSAGetLastError()}')
    ans = socket.socket(fileno=s)
    ans.setblocking(True)
    return ans


class TestSingleInstance(BaseTest):
    @contextmanager
    def listen(self, group):
        if sys.platform == 'win32':
            with self.listen_on_windows(group) as server:
                yield server
            return
        name = f'kitty-ipc-{os.geteuid()}-{group}'
        with ExitStack() as stack:
            server = stack.enter_context(socket.socket(socket.AF_UNIX, socket.SOCK_STREAM))
            if sys.platform.startswith('linux'):
                server.bind('\0' + name)
            elif sys.platform == 'darwin':
                socket_dir = subprocess.check_output(['getconf', 'DARWIN_USER_CACHE_DIR'], text=True).strip()
                path = Path(socket_dir) / name
                lock_path = path.with_suffix('.lock')
                import fcntl

                lock = stack.enter_context(lock_path.open('xb'))
                stack.callback(lock_path.unlink, missing_ok=True)
                fcntl.lockf(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
                server.bind(str(path))
                stack.callback(path.unlink, missing_ok=True)
            else:
                self.skipTest('No single instance socket fixture for this platform')
            server.listen()
            server.settimeout(10)
            yield server

    @contextmanager
    def listen_on_windows(self, group):
        # As the launcher does on Windows: the socket is in a directory that is
        # private to the user and is owned by whoever holds its lock file open
        import _winapi

        from kitty.fast_data_types import win32_unix_listen

        dirs = (os.environ.get(x) for x in ('XDG_RUNTIME_DIR', 'TEMP', 'TMP', 'LOCALAPPDATA'))
        socket_dir = next(x for x in dirs if x and os.path.isdir(x)).rstrip('\\/')
        path = Path(socket_dir) / f'kitty-ipc-{group}'
        with ExitStack() as stack:
            GENERIC_WRITE, OPEN_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, FILE_FLAG_DELETE_ON_CLOSE = 0x40000000, 4, 0x100, 0x04000000
            lock = _winapi.CreateFile(
                f'{path}.lock', GENERIC_WRITE, 0, _winapi.NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, _winapi.NULL
            )
            stack.callback(_winapi.CloseHandle, lock)
            stack.callback(path.unlink, missing_ok=True)
            server = stack.enter_context(socket.socket(fileno=win32_unix_listen(str(path))))
            server.settimeout(10)
            yield server

    def test_single_instance_client(self):
        if sys.platform == 'win32':
            # kitty.exe, the GUI program, starts in the home folder, kitty.com, which shells run, in theirs
            self.check_single_instance_client(kitty_exe(), os.path.expanduser('~'))
            self.check_single_instance_client(kitty_console_exe(), os.getcwd())
        else:
            self.check_single_instance_client(kitty_exe(), os.getcwd())

    def check_single_instance_client(self, exe: str, cwd: str) -> None:
        group = f'test-{os.getpid()}'
        with self.listen(group) as server:
            p = subprocess.Popen(
                [exe, '--single-instance', f'--instance-group={group}', '--title', 'si-test-title'],
                env=dict(os.environ, KITTY_SINGLE_INSTANCE_TEST='xyz'),
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
            )
            try:
                with closing(accept(server)) as peer:
                    data = b''
                    while True:
                        d = peer.recv(8192)
                        if not d:
                            break
                        data += d
                output = p.communicate(timeout=30)[0].decode()
            finally:
                if p.poll() is None:
                    p.kill()
                    p.wait()
            self.assertEqual(p.returncode, 0, f'kitty --single-instance failed with output: {output}')
            msg = json.loads(data.decode('utf-8'))
            self.assertEqual(msg['cmd'], 'new_instance')
            self.assertIn('si-test-title', msg['args'])
            self.assertEqual(os.path.normcase(msg['cwd']), os.path.normcase(cwd))
            self.assertEqual(msg['environ'].get('KITTY_SINGLE_INSTANCE_TEST'), 'xyz')

    def test_logout_restore_launch_in_occupied_group(self):
        from kitty.logout_session import SNAPSHOT_ENV_VAR

        group = f'test-restore-{os.getpid()}'
        with self.listen(group) as server, TemporaryDirectory() as tdir:
            dump = Path(tdir) / 'dump'
            dump.write_text('draw replayed locally\n', encoding='utf-8')
            # Sockets do not work without SYSTEMROOT on Windows
            env = {k: os.environ[k] for k in ('ASAN_OPTIONS', 'DYLD_LIBRARY_PATH', 'LD_LIBRARY_PATH', 'PYTHONHOME', 'SYSTEMROOT') if k in os.environ}
            env.update({'HOME': tdir, 'KITTY_CONFIG_DIRECTORY': tdir, SNAPSHOT_ENV_VAR: tdir})
            # Replay has output of its own when the launcher continues into Python.
            p = subprocess.run(
                [kitty_exe(), '--single-instance', f'--instance-group={group}', '--config=NONE', '--replay-commands', str(dump)],
                env=env,
                stdin=subprocess.DEVNULL,
                capture_output=True,
                text=True,
                timeout=30,
            )
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertEqual(p.stdout, 'replayed locally')
            self.assertFalse(select.select([server], [], [], 0)[0], 'restore was forwarded to the existing instance')
            if sys.platform == 'darwin':
                path = Path(server.getsockname())
                self.assertTrue(path.is_socket())
                self.assertTrue(path.with_suffix('.lock').is_file())
