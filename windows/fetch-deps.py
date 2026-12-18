#!/usr/bin/env python
# License: GPLv3

# Downloads the Windows builds of the libraries kitty needs, and everything they
# depend on, from MSYS2 into build/windows/sysroot, for use when cross compiling.
# Also downloads ConPTY into build/windows/conpty

import hashlib
import os
import shutil
import subprocess
import sys
import urllib.request
import zipfile

MIRROR = 'https://mirror.msys2.org/mingw/ucrt64'
PREFIX = 'mingw-w64-ucrt-x86_64-'
WANTED = 'python harfbuzz freetype fontconfig libpng lcms2 openssl xxhash fribidi cairo brotli zlib vulkan-headers vulkan-loader'.split()
# Header only and not in MSYS2, the same version as in bypy/sources.json
SIMDE_VERSION = '0.8.2'
SIMDE_SHA256 = '59068edc3420e75c5ff85ecfd80a77196fb3a151227a666cc20abb313a5360bf'
SIMDE_URL = f'https://github.com/simd-everywhere/simde/releases/download/v{SIMDE_VERSION}/simde-amalgamated-{SIMDE_VERSION}.tar.xz'
# Microsoft's redistributable version of ConPTY, MIT licensed, newer than the one in Windows
CONPTY_VERSION = '1.25.261109001'
CONPTY_SHA256 = '3d77f535df848e44225c2a8912ac844fecb23f3057732b639f3034b587496f09'
CONPTY_URL = (
    'https://api.nuget.org/v3-flatcontainer/microsoft.windows.console.conpty/'
    f'{CONPTY_VERSION}/microsoft.windows.console.conpty.{CONPTY_VERSION}.nupkg'
)
CONPTY_FILES = 'runtimes/win-x64/native/conpty.dll', 'build/native/runtimes/x64/OpenConsole.exe'
# Compiler runtime packages: the runtime DLLs are needed, the compiler is not
SKIP = {PREFIX + x for x in ('gcc', 'binutils', 'crt', 'headers', 'tcl', 'tk', 'tzdata')}

base = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), 'build', 'windows')
cache = os.path.join(base, 'packages')
sysroot = os.path.join(base, 'sysroot')


def download(url: str) -> bytes:
    with urllib.request.urlopen(url) as r:
        return r.read()


def cached_download(url: str, filename: str, sha256: str) -> str:
    path = os.path.join(cache, filename)
    if os.path.exists(path):
        with open(path, 'rb') as f:
            data = f.read()
    else:
        print('Downloading', filename, file=sys.stderr)
        data = download(url)
    if hashlib.sha256(data).hexdigest() != sha256:
        raise SystemExit(f'The checksum of {filename} is incorrect, if it exists in {cache} delete it and try again')
    if not os.path.exists(path):
        with open(path + '.part', 'wb') as f:
            f.write(data)
        os.replace(path + '.part', path)
    return path


def parse_desc(text: str) -> dict[str, list[str]]:
    ans = {}
    for block in text.split('\n\n'):
        lines = block.strip().splitlines()
        if lines:
            ans[lines[0].strip('%')] = lines[1:]
    return ans


def read_database() -> dict[str, dict[str, list[str]]]:
    path = os.path.join(cache, 'ucrt64.db')
    dest = os.path.join(cache, 'db')
    with open(path, 'wb') as f:
        f.write(download(f'{MIRROR}/ucrt64.db'))
    shutil.rmtree(dest, ignore_errors=True)
    os.makedirs(dest)
    subprocess.check_call(['tar', '-xf', path, '-C', dest])
    ans = {}
    for x in os.listdir(dest):
        with open(os.path.join(dest, x, 'desc'), encoding='utf-8') as f:
            desc = parse_desc(f.read())
        ans[desc['NAME'][0]] = desc
    return ans


def main() -> None:
    os.makedirs(cache, exist_ok=True)
    db = read_database()
    provides = {p.partition('=')[0]: name for name, d in db.items() for p in d.get('PROVIDES', ())}
    queue, packages = [PREFIX + x for x in WANTED], {}
    while queue:
        name = queue.pop()
        for sep in '<>=':
            name = name.partition(sep)[0]
        if name not in db:
            name = provides.get(name, name)
        if name in packages or name in SKIP:
            continue
        if name not in db:
            raise SystemExit(f'The package {name} was not found in MSYS2')
        packages[name] = db[name]
        queue.extend(db[name].get('DEPENDS', ()))

    shutil.rmtree(sysroot, ignore_errors=True)
    os.makedirs(sysroot)
    for name, desc in sorted(packages.items()):
        filename, sha256 = desc['FILENAME'][0], desc['SHA256SUM'][0]
        path = cached_download(f'{MIRROR}/{filename}', filename, sha256)
        subprocess.check_call(['tar', '-xf', path, '-C', sysroot, '--strip-components=1'])
    path = cached_download(SIMDE_URL, f'simde-{SIMDE_VERSION}.tar.xz', SIMDE_SHA256)
    simde = os.path.join(sysroot, 'include', 'simde')
    os.makedirs(simde)
    subprocess.check_call(['tar', '-xf', path, '-C', simde, '--strip-components=1'])
    path = cached_download(CONPTY_URL, f'conpty-{CONPTY_VERSION}.zip', CONPTY_SHA256)
    conpty = os.path.join(base, 'conpty')
    os.makedirs(conpty, exist_ok=True)
    with zipfile.ZipFile(path) as zf:
        for x in CONPTY_FILES:
            with open(os.path.join(conpty, os.path.basename(x)), 'wb') as f:
                f.write(zf.read(x))
    print(f'Installed {len(packages)} packages, simde and ConPTY into {base}')


if __name__ == '__main__':
    main()
