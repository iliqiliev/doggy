#!/usr/bin/env python
# License: GPLv3

# Generates the Go code of kitten, as setup.py does with gen/go_code.py, with
# the Windows build of kitty, in Wine when cross compiling, run from the root
# of the source tree: kitty.exe +launch windows/gen-go-code.py
# gofmt is not run, the Go code is formatted by build-kitten.py, as gofmt may
# not be where kitty.exe runs. Python on Windows writes CRLF line endings,
# build-kitten.py converts them.

import os
import runpy
import subprocess
import sys
from typing import Any

sys.path.insert(0, os.getcwd())
orig_run = subprocess.run


def run(cmd: Any, *a: Any, **kw: Any) -> Any:
    if cmd and cmd[0] == 'gofmt':
        return subprocess.CompletedProcess(cmd, 0, kw.get('input'), '')
    return orig_run(cmd, *a, **kw)


subprocess.run = run  # type: ignore[assignment]
m = runpy.run_path(os.path.join(os.getcwd(), 'gen'))
m['main']([sys.executable, 'go-code'])
