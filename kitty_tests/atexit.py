#!/usr/bin/env python
# License: GPLv3 Copyright: 2025, Kovid Goyal <kovid at kovidgoyal.net>


import os
import queue
import shutil
import signal
import subprocess
import tempfile
import threading
import time

from kitty.constants import is_windows, kitten_exe, kitty_exe
from kitty.shm import SharedMemory

from .base import BaseTest


def wait_for_exit(pid: int, timeout: float = 10) -> None:
    from kitty.utils import is_pid_alive

    end = time.monotonic() + timeout
    while is_pid_alive(pid) and time.monotonic() < end:
        time.sleep(0.05)


class Atexit(BaseTest):
    def setUp(self):
        self.tdir = tempfile.mkdtemp()

    def tearDown(self):
        shutil.rmtree(self.tdir)

    def test_go_atexit(self):
        cp = subprocess.run([kitten_exe(), '__atexit__', 'test'], cwd=self.tdir)
        self.ae(cp.returncode, 0)
        self.assertFalse(os.listdir(self.tdir))

    def test_atexit(self):

        def r(action='close'):
            p = subprocess.Popen(
                [
                    kitty_exe(),
                    '+runpy',
                    f"""\
import subprocess, sys
p = subprocess.Popen([{kitten_exe()!r}, '__atexit__'], stdin=sys.stdin)
print(p.pid, flush=True)
raise SystemExit(p.wait())
""",
                ],
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
            )
            # A thread, as select() works only with sockets on Windows
            lines: queue.Queue[bytes] = queue.Queue()

            def reader() -> None:
                for line in p.stdout:
                    lines.put(line)
                lines.put(b'')

            threading.Thread(target=reader, daemon=True).start()

            def read():
                try:
                    return lines.get(timeout=10).rstrip().decode()
                except queue.Empty:
                    raise TimeoutError('Timed out waiting for read from child')

            atexit_pid = int(read())
            for i in range(2):
                with open(os.path.join(self.tdir, str(i)), 'w') as f:
                    p.stdin.write(f'unlink {f.name}\n'.encode())
                    p.stdin.flush()
                self.ae(read(), str(i + 1))
            sdir = os.path.join(self.tdir, 'd')
            os.mkdir(sdir)
            p.stdin.write(f'rmtree {sdir}\n'.encode())
            p.stdin.flush()
            open(os.path.join(sdir, 'f'), 'w').close()
            self.ae(read(), str(i + 2))
            shm = SharedMemory(size=64)
            shm.write(b'1' * 64)
            shm.flush()
            p.stdin.write(f'shm_unlink {shm.name}\n'.encode())
            p.stdin.flush()
            self.ae(read(), str(i + 3))

            self.assertTrue(os.listdir(self.tdir))
            with SharedMemory(shm.name) as shm2:
                self.ae(shm2.read()[:64], b'1' * 64)

            if not is_windows:  # where os.kill() terminates processes
                # Ensure child is ignoring signals
                os.kill(atexit_pid, signal.SIGINT)
                os.kill(atexit_pid, signal.SIGTERM)
            if action == 'close':
                p.stdin.close()
            elif action == 'terminate':
                p.terminate()
            else:
                p.kill()
            p.wait(10)
            if action != 'close':
                p.stdin.close()
            self.assertFalse(read())
            p.stdout.close()
            if is_windows:
                # Not a child of this process, wait for it to clean up and exit
                wait_for_exit(atexit_pid)
            self.assertFalse(os.listdir(self.tdir))
            # On Windows waitpid() takes a process handle, which it closes,
            # not a pid, so it would close a handle of this process that has
            # the same value as the pid, such as the one of shm
            if not is_windows:
                try:
                    os.waitpid(atexit_pid, 0)
                except (ChildProcessError, OSError):
                    pass
            if is_windows:
                # Shared memory exists there while a handle to it is open
                shm.close()
                shm.unlink()
            self.assertRaises(FileNotFoundError, lambda: SharedMemory(shm.name))

        r('close')
        r('terminate')
        r('kill')
