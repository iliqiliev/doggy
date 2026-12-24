# Runs the Python tests of kitty on Windows, with the kitty of a bundle, see
# bundle.py, each module of kitty_tests in a process of its own, with a
# timeout. Run it from the root of the source tree, which has kitty_tests:
#
#   path\to\kitty\bin\kitty.com +launch windows\run-tests.py [module ...]
#
# It prints a line per module, the output of the modules that failed, and
# exits with 1 when any did. Go tests are not run, as they need Go.

import os
import subprocess
import sys
import time
import unittest

TIMEOUT = 300  # seconds per module
here = os.path.dirname(os.path.abspath(__file__))
src = os.path.dirname(here)


def run_module(name: str) -> int:
    # After the code of the bundle, so that kitty is not imported from the source tree
    sys.path.append(src)
    from kitty_tests.main import env_for_python_tests

    suite = unittest.defaultTestLoader.loadTestsFromName(f'kitty_tests.{name}')
    with env_for_python_tests():
        r = unittest.TextTestRunner(verbosity=2, stream=sys.stdout).run(suite)
    return 0 if r.wasSuccessful() else 1


def main() -> int:
    from kitty.constants import kitty_console_exe

    tests = os.path.join(src, 'kitty_tests')
    modules = sorted(x[:-3] for x in os.listdir(tests) if x.endswith('.py') and x not in ('__init__.py', 'main.py', 'gr.py'))
    if wanted := sys.argv[1:]:
        modules = [m for m in modules if m in wanted]
    failed = []
    for m in modules:
        st = time.monotonic()
        try:
            p = subprocess.run(
                [kitty_console_exe(), '+launch', os.path.abspath(__file__), '--module', m],
                capture_output=True,
                timeout=TIMEOUT,
                stdin=subprocess.DEVNULL,
            )
            out, status = p.stdout + p.stderr, ('ok' if p.returncode == 0 else f'FAILED ({p.returncode})')
        except subprocess.TimeoutExpired as e:
            out, status = (e.stdout or b'') + (e.stderr or b''), 'TIMEOUT'
        print(f'{m:24} {status:12} {time.monotonic() - st:6.1f}s', flush=True)
        if status != 'ok':
            failed.append((m, out.decode('utf-8', 'replace')))
    for m, out in failed:
        print(f'\n===== {m} =====\n{out}', flush=True)
    print(f'\n{len(modules) - len(failed)} of {len(modules)} modules passed', flush=True)
    return 1 if failed else 0


if __name__ == '__main__':  # multiprocessing workers of the tests import this module
    if len(sys.argv) > 2 and sys.argv[1] == '--module':
        sys.exit(run_module(sys.argv[2]))
    sys.exit(main())
