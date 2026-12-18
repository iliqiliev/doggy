#!/bin/bash
# Syntax checks the C core of kitty with MinGW-w64, to track the progress of the
# port. Run fetch-deps.py first. Errors are saved in build/windows/survey

cd "$(dirname "$0")/.." || exit 1
# -mno-ms-bitfields gives bitfields the same layout as on other platforms, which
# kitty depends on. The layouts of the structs in Python.h do not change with it.
sysroot=$PWD/build/windows/sysroot
logs=build/windows/survey
rm -rf "$logs"
mkdir -p "$logs"
export PKG_CONFIG_LIBDIR=$sysroot/lib/pkgconfig
read -ra deps < <(pkg-config --define-prefix --cflags python3 harfbuzz fribidi cairo-fc libpng lcms2 libcrypto libxxhash)
cflags=(
    -std=c11 -Wall -Wextra -Wno-missing-field-initializers -fwrapv -pthread -mno-ms-bitfields -D_GNU_SOURCE -D_WIN32_WINNT=0x0A00 -DNDEBUG
    -D_FILE_OFFSET_BITS=64 -DPRIMARY_VERSION=4000 -DSECONDARY_VERSION=51 '-DXT_VERSION="0"'
    -include windows/compat/compat.h -Iwindows/compat -I. -Ikitty "${deps[@]}" -I"$sysroot/include"
)
check() {
    log=$logs/${1//\//_}.log
    if x86_64-w64-mingw32-gcc "${cflags[@]}" -fsyntax-only "$1" 2>"$log"; then
        echo "ok    $1"
    else
        echo "FAIL  $1: $(grep -c 'error:' "$log") errors, first: $(grep -m1 'error:' "$log" | sed 's/.*error: //' | cut -c1-100)"
    fi
}
# gpu/vulkan is not included as only the OpenGL driver is being ported
for f in kitty/*.c gpu/*.c gpu/opengl/*.c 3rdparty/ringbuf/ringbuf.c; do
    case $f in
        */macos_process_info.c | */egl.c | */glx.c | */systemd.c | */utmp.c) ;; # not used on Windows
        *) [[ -f $f ]] && check "$f" ;;
    esac
done | sort | tee "$logs/summary.txt"
echo "$(grep -c '^ok' "$logs/summary.txt") of $(wc -l <"$logs/summary.txt") files compile"
