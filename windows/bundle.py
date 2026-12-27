#!/usr/bin/env python
# License: GPLv3

# Puts kitty for Windows together in build/windows/bundle/kitty, from what make
# built in build/windows and the libraries fetch-deps.py put in
# build/windows/sysroot, in the layout of kitty's Linux packages:
#
#   bin/kitty.exe            the launcher, with the DLLs it and the modules need
#   bin/kitty.com            the same as a console program, for use in shells
#   bin/kitty-slangc.exe     the shader compiler, with the DLLs of shader-slang
#   bin/kitten.exe           kitten, if it was built, see build-kitten.py
#   lib/python3.x/           the standard library of Python
#   lib/kitty/               kitty's Python code, modules, ConPTY, Mesa and shaders
#   etc/fonts/               the configuration of fontconfig, found from its DLL
#
# Then finishes it: compiles the shaders and the Python code by running
# kitty.exe in Wine, unless --skip-shaders is given, and packs the bundle into
# build/windows/kitty.tar.xz. Run it after
# make -C windows fast_data_types modules launcher slangc. kitten needs the
# bundle to generate its Go code, so to include it, lay out the bundle with
# --no-finish, run make -C windows go-code kitten and finish it with --finish.

import glob
import lzma
import os
import runpy
import shutil
import subprocess
import sys
import tarfile

src = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
build = os.path.join(src, 'build', 'windows')
sysroot = os.path.join(build, 'sysroot')
dest = os.path.join(build, 'bundle', 'kitty')
pe_imports = runpy.run_path(os.path.join(src, 'windows', 'fetch-deps.py'), run_name='bundle')['pe_imports']
# The version of Python in the sysroot
PYVER = os.path.basename(glob.glob(os.path.join(sysroot, 'lib', 'python3.*'))[0])[len('python') :]
# The parts of the standard library kitty does not need
STDLIB_SKIP = {'test', 'idlelib', 'tkinter', 'turtledemo', 'ensurepip', 'lib2to3', 'curses', 'sqlite3', '__pycache__', 'site-packages', 'config-' + PYVER}
# The start of the names of its extension modules that kitty does not need, the
# tests of Python, Tk, curses and SQLite
DYNLOAD_SKIP = '_test', '_ctypes_test', '_xxtestfuzz', 'xxlimited', 'xxsubtype', '_tkinter', '_curses', '_sqlite3'
SLANG_DLLS = 'slang-compiler.dll', 'slang-glslang.dll', 'slang-glsl-module.dll'


def copy_dll_dependencies(binaries: list[str], bindir: str) -> int:
    # Copies the DLLs from the sysroot that the binaries need, and the DLLs those need,
    # the others are from Windows
    available = {x.lower(): os.path.join(sysroot, 'bin', x) for x in os.listdir(os.path.join(sysroot, 'bin')) if x.lower().endswith('.dll')}
    needed: set[str] = set()
    queue = [y for x in binaries for y in pe_imports(x)]
    while queue:
        name = queue.pop().lower()
        if name in available and name not in needed:
            needed.add(name)
            queue.extend(pe_imports(available[name]))
    for name in needed:
        shutil.copy2(available[name], bindir)
    return len(needed)


def kitty_ignore(parent: str, entries: list[str]) -> list[str]:
    # The files of kitty's Python code, as in package() of setup.py
    allowed = {'py', 'pyi', 'slang', 'pipeline', 'glsl'}
    return [x for x in entries if x == '__pycache__' or ('.' in x and x.rpartition('.')[2] not in allowed) or x in ('launcher', 'kitty-slangc')]


def main() -> None:
    args = sys.argv[1:]
    if '--finish' not in args:
        lay_out()
        if '--no-finish' in args:
            return
    finish(skip_shaders='--skip-shaders' in args)


def lay_out() -> None:
    shutil.rmtree(dest, ignore_errors=True)
    bindir, libdir = os.path.join(dest, 'bin'), os.path.join(dest, 'lib', 'kitty')
    os.makedirs(bindir)
    # kitty's Python code and its data
    shutil.copytree(os.path.join(src, 'kitty'), os.path.join(libdir, 'kitty'), ignore=kitty_ignore)
    shutil.copytree(os.path.join(src, 'kittens'), os.path.join(libdir, 'kittens'), ignore=kitty_ignore)
    shutil.copytree(os.path.join(src, 'shell-integration'), os.path.join(libdir, 'shell-integration'))
    if os.path.isdir(os.path.join(src, 'fonts')):
        shutil.copytree(os.path.join(src, 'fonts'), os.path.join(libdir, 'fonts'))
    shutil.copy2(os.path.join(src, '__main__.py'), libdir)
    os.makedirs(os.path.join(libdir, 'logo'))
    for x in ('kitty-128.png', 'kitty.png', 'beam-cursor.png', 'beam-cursor@2x.png'):
        shutil.copy2(os.path.join(src, 'logo', x), os.path.join(libdir, 'logo'))
    os.makedirs(os.path.join(libdir, 'terminfo'))
    for x in ('kitty.terminfo', 'kitty.termcap'):
        shutil.copy2(os.path.join(src, 'terminfo', x), os.path.join(libdir, 'terminfo'))
    # The modules, and what they load from next to themselves
    modules = [os.path.join(build, 'kitty', x) for x in ('fast_data_types.pyd', 'glfw-win32.dll', 'opengl.dll')]
    for x in modules:
        shutil.copy2(x, os.path.join(libdir, 'kitty'))
    rsync = os.path.join(build, 'kittens', 'transfer', 'rsync.pyd')
    shutil.copy2(rsync, os.path.join(libdir, 'kittens', 'transfer'))
    modules.append(rsync)
    shutil.copytree(os.path.join(build, 'conpty'), os.path.join(libdir, 'kitty', 'conpty'))
    if os.path.isdir(os.path.join(build, 'mesa')):
        shutil.copytree(os.path.join(build, 'mesa'), os.path.join(libdir, 'kitty', 'mesa'))
    # Executables
    exes = [os.path.join(build, x) for x in ('kitty.exe', 'kitty.com')] + [os.path.join(build, 'kitty', 'launcher', 'kitty-slangc.exe')]
    for x in exes:
        shutil.copy2(x, bindir)
    for x in SLANG_DLLS:
        shutil.copy2(os.path.join(build, 'slang', x), bindir)
    # Python
    pydir = os.path.join(sysroot, 'lib', f'python{PYVER}')

    def stdlib_skip(parent: str, entries: list[str]) -> list[str]:
        is_dynload = os.path.basename(parent) == 'lib-dynload'
        return [x for x in entries if x in STDLIB_SKIP or (is_dynload and x.startswith(DYNLOAD_SKIP))]

    stdlib = os.path.join(dest, 'lib', f'python{PYVER}')
    shutil.copytree(pydir, stdlib, ignore=stdlib_skip)
    os.makedirs(os.path.join(stdlib, 'site-packages'))
    extensions = glob.glob(os.path.join(stdlib, 'lib-dynload', '*.pyd'))
    num = copy_dll_dependencies(modules + exes + extensions, bindir)
    # Without the debug information of the binaries built here, the others
    # were built without it
    ours = [os.path.join(bindir, os.path.basename(x)) for x in exes] + [os.path.join(libdir, os.path.relpath(x, build)) for x in modules]
    subprocess.check_call([os.environ.get('STRIP', 'x86_64-w64-mingw32-strip'), '--strip-unneeded'] + ours)
    # fontconfig
    shutil.copytree(os.path.join(sysroot, 'etc', 'fonts'), os.path.join(dest, 'etc', 'fonts'))
    # The cache of fontconfig in the XDG cache directory, as kitty's own cache,
    # instead of %LOCALAPPDATA%, which comes first in its configuration
    fonts_conf = os.path.join(dest, 'etc', 'fonts', 'fonts.conf')
    with open(fonts_conf) as f:
        conf = f.read()
    local_appdata = '\t<cachedir>LOCAL_APPDATA_FONTCONFIG_CACHE</cachedir>\n'
    if local_appdata not in conf:
        raise SystemExit(f'The cache directories in {fonts_conf} are not as expected')
    with open(fonts_conf, 'w') as f:
        f.write(conf.replace(local_appdata, ''))
    shutil.copy2(os.path.join(src, 'windows', '55-kitty-windows.conf'), os.path.join(dest, 'etc', 'fonts', 'conf.d'))
    print(f'Put kitty, with {num} DLLs, into {dest}')


def finish(skip_shaders: bool) -> None:
    if not os.path.isdir(dest):
        raise SystemExit(f'There is no bundle in {dest} to finish, run bundle.py without --finish')
    bindir, libdir = os.path.join(dest, 'bin'), os.path.join(dest, 'lib', 'kitty')
    # Go, without DLLs of its own
    kitten = os.path.join(build, 'kitten.exe')
    if os.path.exists(kitten):
        shutil.copy2(kitten, bindir)
    else:
        print('kitten.exe was not built, the features of kitty that need it are not available', file=sys.stderr)
    # Running kitty, such as to generate the Go code of kitten, writes bytecode,
    # which compile_python() would keep, there is none in a new bundle
    remove_bytecode_caches(dest)
    if not skip_shaders:
        compile_shaders(libdir)
        compile_python(libdir)
    pack_bundle()


def remove_bytecode_caches(top: str) -> None:
    for root, dirs, files in os.walk(top):
        if '__pycache__' in dirs:
            shutil.rmtree(os.path.join(root, '__pycache__'))
            dirs.remove('__pycache__')


def compile_shaders(libdir: str) -> None:
    # The shaders are the same on every platform, but kitty-slangc is the Windows build, so run it in Wine
    from setup import gpu_driver_shader_targets  # type: ignore

    # OpenGL is the only GPU driver on Windows so far
    targets = ','.join(gpu_driver_shader_targets('opengl'))
    env = dict(os.environ, WINEDEBUG='-all')
    # Run from the source tree, as it uses setup.py, the intermediate files are kept between runs
    script = os.path.join('kitty', 'shaders', 'slang.py')
    cmd = [
        'wine',
        os.path.join(dest, 'bin', 'kitty.exe'),
        '+launch',
        script,
        f'--targets={targets}',
        os.path.join(build, 'shaders'),
        os.path.join(libdir, 'shaders'),
    ]
    subprocess.check_call(cmd, cwd=src, env=env)


# Run by the Python of the bundle, so that the bytecode is for its version, and
# with optimization level 2, as the launcher uses it
COMPILE_PYTHON = """
import compileall, py_compile, sys
stdlib, stdlib_name, *kitty_dirs = sys.argv[1:]
ok = compileall.compile_dir(
    stdlib, ddir=stdlib_name, quiet=1, legacy=True, optimize=2, invalidation_mode=py_compile.PycInvalidationMode.UNCHECKED_HASH)
for x in kitty_dirs:
    ok = compileall.compile_dir(x, quiet=1, force=True, optimize=2, invalidation_mode=py_compile.PycInvalidationMode.CHECKED_HASH) and ok
raise SystemExit(0 if ok else 'Compiling the Python code failed')
"""


def compile_python(libdir: str) -> None:
    # Otherwise Python compiles the modules at the first start after every
    # install or update. Like the builds of upstream, which freeze it, the
    # standard library is only bytecode. kitty's code keeps its sources, for
    # readable tracebacks, and its bytecode is checked against them, since the
    # modification times of files in zips are only accurate to two seconds.
    def wine_path(path: str) -> str:
        return 'Z:' + path.replace('/', '\\')

    stdlib = os.path.join(dest, 'lib', f'python{PYVER}')
    cmd = ['wine', os.path.join(dest, 'bin', 'kitty.exe'), '+runpy', COMPILE_PYTHON, wine_path(stdlib), f'python{PYVER}']
    cmd += [wine_path(os.path.join(libdir, x)) for x in ('kitty', 'kittens')]
    subprocess.check_call(cmd, env=dict(os.environ, WINEDEBUG='-all'))
    num = 0
    for root, dirs, files in os.walk(stdlib):
        for f in files:
            if f.endswith('.py') and f + 'c' in files:
                os.remove(os.path.join(root, f))
                num += 1
    # Python wrote bytecode of the modules it imported to compile the others,
    # which is not used without their sources
    remove_bytecode_caches(stdlib)
    print(f'Compiled the Python code, {num} modules of the standard library are now only bytecode')


def pack_bundle() -> None:
    # Windows 11 unpacks .tar.xz itself, in Explorer and with tar. The x86
    # filter makes the code in the executables compress a third better, and
    # the dictionary is large enough for the DLLs, as is the memory needed to
    # unpack it.
    path = os.path.join(build, 'kitty.tar.xz')
    filters = [{'id': lzma.FILTER_X86}, {'id': lzma.FILTER_LZMA2, 'preset': 9 | lzma.PRESET_EXTREME, 'dict_size': 128 * 1024 * 1024}]

    def anonymous(info: tarfile.TarInfo) -> tarfile.TarInfo:
        info.uid = info.gid = 0
        info.uname = info.gname = ''
        return info

    with lzma.open(path + '.part', 'w', format=lzma.FORMAT_XZ, check=lzma.CHECK_CRC64, filters=filters) as f:
        with tarfile.open(fileobj=f, mode='w|', format=tarfile.PAX_FORMAT) as tf:
            tf.add(dest, arcname=os.path.basename(dest), filter=anonymous)
    os.replace(path + '.part', path)
    print(f'Packed it into {path}, {os.path.getsize(path) / 1e6:.0f} MB')


if __name__ == '__main__':
    sys.path.insert(0, src)
    main()
