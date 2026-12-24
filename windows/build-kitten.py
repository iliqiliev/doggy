#!/usr/bin/env python
# License: GPLv3

# Builds kitten.exe, the Go half of kitty, into build/windows, after its Go
# code was generated with gen-go-code.py, see the go-code target of the Makefile.
#
# go-shm, the shared memory module kitten uses, has no Windows support yet, so
# the module is copied into build/windows/go-shm with go-shm.patch applied,
# which adds it, and kitten is built with a copy of go.mod that replaces the
# module with the patched copy, leaving go.mod as it is. With the argument
# --modfile-only, only makes that copy of go.mod, build/windows/kitten.mod, for
# example, to run the Go tests on Windows with go test -modfile.

import glob
import os
import re
import shutil
import subprocess
import sys

src = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
base = os.path.join(src, 'build', 'windows')
GO_SHM = 'github.com/kovidgoyal/go-shm/v3'


def go(*args: str, **kw: object) -> str:
    return subprocess.check_output([os.environ.get('GO', 'go')] + list(args), cwd=src, text=True, **kw).strip()  # type: ignore


def generated_go_files() -> list[str]:
    ans = []
    for pattern in ('*_generated.go', '*_generated_test.go', '*_generated.s', '*_generated_test.s'):
        ans += [x for x in glob.glob(os.path.join(src, '**', pattern), recursive=True) if not x.startswith(os.path.join(src, 'build') + os.sep)]
    return ans


def normalize_generated_files() -> None:
    files = generated_go_files()
    if not files:
        raise SystemExit('The Go code of kitten has not been generated, see the go-code target of windows/Makefile')
    for path in files:
        with open(path, 'rb') as f:
            data = f.read()
        if b'\r\n' in data:
            with open(path, 'wb') as f:
                f.write(data.replace(b'\r\n', b'\n'))
    subprocess.check_call([os.environ.get('GOFMT', 'gofmt'), '-s', '-w'] + [x for x in files if x.endswith('.go')])


def make_writable(top: str) -> None:
    os.chmod(top, 0o755)
    for dirpath, dirnames, filenames in os.walk(top):
        for x in dirnames:
            os.chmod(os.path.join(dirpath, x), 0o755)
        for x in filenames:
            os.chmod(os.path.join(dirpath, x), 0o644)


def patched_go_shm() -> str:
    go('mod', 'download', GO_SHM)
    orig = go('list', '-m', '-f', '{{.Dir}}', GO_SHM)
    dest = os.path.join(base, 'go-shm')
    if os.path.exists(dest):
        make_writable(dest)
        shutil.rmtree(dest)
    shutil.copytree(orig, dest)
    # The module cache is read-only
    make_writable(dest)
    # Outside of a repository, so that git does not ignore the paths of the patch as outside of kitty's
    env = dict(os.environ, GIT_CEILING_DIRECTORIES=base)
    subprocess.check_call(['git', 'apply', os.path.join(src, 'windows', 'go-shm.patch')], cwd=dest, env=env)
    return dest


def write_modfile() -> tuple[str, str]:
    go_shm = patched_go_shm()
    with open(os.path.join(src, 'go.mod')) as f:
        gomod = f.read()
    m = re.search(r'^module\s+(\S+)', gomod, flags=re.M)
    assert m is not None
    modpath = m.group(1)
    modfile = os.path.join(base, 'kitten.mod')
    with open(modfile, 'w') as f:
        f.write(gomod + f'\nreplace {GO_SHM} => {go_shm}\n')
    shutil.copy2(os.path.join(src, 'go.sum'), os.path.join(base, 'kitten.sum'))
    return modpath, modfile


def main() -> None:
    if sys.argv[1:] == ['--modfile-only']:
        print(f'Wrote {write_modfile()[1]}')
        return
    normalize_generated_files()
    modpath, modfile = write_modfile()
    vcs_rev = subprocess.check_output(['git', 'rev-parse', 'HEAD'], cwd=src, text=True).strip()
    ldflags = f'-s -w -X {modpath}.VCSRevision={vcs_rev} -X {modpath}.IsFrozenBuild=true'
    env = dict(os.environ, GOOS='windows', GOARCH='amd64', CGO_ENABLED='0')
    # As in go_experiments_env() in setup.py
    experiments = [x for x in env.get('GOEXPERIMENT', '').split(',') if x]
    if 'simd' not in experiments:
        env['GOEXPERIMENT'] = ','.join(experiments + ['simd'])
    dest = os.path.join(base, 'kitten.exe')
    cmd = [os.environ.get('GO', 'go'), 'build', f'-modfile={modfile}', '-ldflags', ldflags, '-o', dest] + sys.argv[1:] + ['./tools/cmd']
    subprocess.check_call(cmd, cwd=src, env=env)
    print(f'Built {dest}')


if __name__ == '__main__':
    main()
