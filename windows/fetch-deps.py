#!/usr/bin/env python
# License: GPLv3

# Downloads the Windows builds of the libraries kitty needs, and everything they
# depend on, from MSYS2 into build/windows/sysroot, for use when cross compiling.
# Also downloads ConPTY into build/windows/conpty, and the Symbols Nerd Font that
# kitty includes into fonts, where setup.py puts it on other systems
#
# With the argument mesa, instead puts the DLLs of Mesa that its opengl32.dll
# needs into build/windows/mesa, for software rendering on machines without
# OpenGL drivers, such as virtual machines. The OpenGL driver of kitty looks for
# them in a mesa folder next to the module it is in, see load_opengl32() in
# gpu/opengl/wgl.c, so this is the folder window-test.exe uses.
#
# With the argument slang, instead puts the headers of the shader-slang compiler
# and the DLLs it needs to compile to GLSL into build/windows/slang, the same
# version as kitty's own builds use, see bypy/sources.json. They are for
# kitty-slangc.exe, which compiles kitty's shaders, see kitty/launcher/slangc.cpp.

import hashlib
import os
import shutil
import struct
import subprocess
import sys
import urllib.request
import zipfile

MIRROR = 'https://mirror.msys2.org/mingw/ucrt64'
PREFIX = 'mingw-w64-ucrt-x86_64-'
# libsystre is the POSIX regex of kitty, as pkg-config gnurx
WANTED = 'python harfbuzz freetype fontconfig libpng lcms2 openssl xxhash fribidi cairo brotli zlib libsystre vulkan-headers vulkan-loader'.split()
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
SLANG_VERSION = '2026.14.1'
SLANG_SHA256 = '5ed0a59d650a0af0aca45d5db4e083b3d8fb5cea05748747dd95dfbe9c580658'
SLANG_URL = f'https://github.com/shader-slang/slang/releases/download/v{SLANG_VERSION}/slang-{SLANG_VERSION}-windows-x86_64.zip'
# slang-llvm is only needed for compiling to CPU code
SLANG_DLLS = 'slang-compiler.dll', 'slang-glslang.dll', 'slang-glsl-module.dll'
CONPTY_FILES = 'runtimes/win-x64/native/conpty.dll', 'build/native/runtimes/x64/OpenConsole.exe'
# kitty's CI uses the latest version
NERD_FONTS_VERSION = '3.5.1'
NERD_FONTS_SHA256 = '01172f37db8543edb102e5cb5c64101c9f4686630804d49b419aa07b23a69996'
NERD_FONTS_URL = f'https://github.com/ryanoasis/nerd-fonts/releases/download/v{NERD_FONTS_VERSION}/NerdFontsSymbolsOnly.tar.xz'
NERD_FONT = 'SymbolsNerdFontMono-Regular.ttf'
# Compiler runtime packages: the runtime DLLs are needed, the compiler is not
SKIP = {PREFIX + x for x in ('gcc', 'binutils', 'crt', 'headers', 'tcl', 'tk', 'tzdata')}

src = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
base = os.path.join(src, 'build', 'windows')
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


def resolve(db: dict[str, dict[str, list[str]]], wanted: list[str]) -> dict[str, dict[str, list[str]]]:
    provides = {p.partition('=')[0]: name for name, d in db.items() for p in d.get('PROVIDES', ())}
    queue, packages = [PREFIX + x for x in wanted], {}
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
    return packages


def install(packages: dict[str, dict[str, list[str]]], dest: str) -> None:
    shutil.rmtree(dest, ignore_errors=True)
    os.makedirs(dest)
    for name, desc in sorted(packages.items()):
        filename, sha256 = desc['FILENAME'][0], desc['SHA256SUM'][0]
        path = cached_download(f'{MIRROR}/{filename}', filename, sha256)
        subprocess.check_call(['tar', '-xf', path, '-C', dest, '--strip-components=1'])


def pe_imports(path: str) -> list[str]:
    # The names of the DLLs a PE file imports from
    with open(path, 'rb') as f:
        data = f.read()
    pe = struct.unpack_from('<I', data, 0x3C)[0]
    if data[pe : pe + 4] != b'PE\0\0':
        raise ValueError(f'{path} is not a PE file')
    num_sections, optional_header_size = struct.unpack_from('<H', data, pe + 6)[0], struct.unpack_from('<H', data, pe + 20)[0]
    optional_header = pe + 24
    is_64bit = struct.unpack_from('<H', data, optional_header)[0] == 0x20B
    import_table = struct.unpack_from('<I', data, optional_header + (112 if is_64bit else 96) + 8)[0]
    sections = optional_header + optional_header_size

    def offset(rva: int) -> int:
        for i in range(num_sections):
            virtual_size, virtual_address, raw_size, raw_offset = struct.unpack_from('<IIII', data, sections + 40 * i + 8)
            if virtual_address <= rva < virtual_address + max(virtual_size, raw_size):
                return rva - virtual_address + raw_offset
        raise ValueError(f'{path} has an invalid address: {rva:#x}')

    ans = []
    if import_table:
        pos = offset(import_table)
        while name := struct.unpack_from('<I', data, pos + 12)[0]:
            start = offset(name)
            ans.append(data[start : data.index(b'\0', start)].decode())
            pos += 20
    return ans


def install_mesa(db: dict[str, dict[str, list[str]]]) -> None:
    tree, dest = os.path.join(base, 'mesa-packages'), os.path.join(base, 'mesa')
    install(resolve(db, ['mesa']), tree)
    bindir = os.path.join(tree, 'bin')
    available = {x.lower(): x for x in os.listdir(bindir)}
    needed, queue = set(), ['opengl32.dll']
    while queue:
        name = available.get(queue.pop().lower())
        if name and name not in needed:  # the others are from Windows
            needed.add(name)
            queue.extend(pe_imports(os.path.join(bindir, name)))
    shutil.rmtree(dest, ignore_errors=True)
    os.makedirs(dest)
    for name in needed:
        shutil.copy2(os.path.join(bindir, name), dest)
    shutil.rmtree(tree)
    size = sum(os.path.getsize(os.path.join(dest, x)) for x in needed)
    print(f'Installed the {len(needed)} DLLs of Mesa, {size / 1e6:.0f} MB, into {dest}')


def install_slang() -> None:
    path = cached_download(SLANG_URL, f'slang-{SLANG_VERSION}.zip', SLANG_SHA256)
    dest = os.path.join(base, 'slang')
    shutil.rmtree(dest, ignore_errors=True)
    os.makedirs(os.path.join(dest, 'include'))
    with zipfile.ZipFile(path) as zf:
        for name in zf.namelist():
            if name.startswith('include/') and not name.endswith('/'):
                with open(os.path.join(dest, 'include', os.path.basename(name)), 'wb') as f:
                    f.write(zf.read(name))
        for x in SLANG_DLLS:
            with open(os.path.join(dest, x), 'wb') as f:
                f.write(zf.read(f'bin/{x}'))
    print(f'Installed shader-slang {SLANG_VERSION} into {dest}')


def main() -> None:
    os.makedirs(cache, exist_ok=True)
    if sys.argv[1:] == ['slang']:
        return install_slang()
    db = read_database()
    if sys.argv[1:] == ['mesa']:
        return install_mesa(db)
    packages = resolve(db, WANTED)
    install(packages, sysroot)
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
    fonts = os.path.join(src, 'fonts')
    if not os.path.exists(os.path.join(fonts, NERD_FONT)):
        path = cached_download(NERD_FONTS_URL, f'nerd-fonts-{NERD_FONTS_VERSION}.tar.xz', NERD_FONTS_SHA256)
        os.makedirs(fonts, exist_ok=True)
        subprocess.check_call(['tar', '-xf', path, '-C', fonts, NERD_FONT])
    print(f'Installed {len(packages)} packages, simde and ConPTY into {base}, and {NERD_FONT} into {fonts}')


if __name__ == '__main__':
    main()
