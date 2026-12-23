#!/bin/bash
# Syntax checks the C core of kitty with MinGW-w64, to track the progress of the
# port. Run fetch-deps.py first. Errors are saved in build/windows/survey
# With file names as arguments, checks only those and prints all the errors.

cd "$(dirname "$0")/.." || exit 1
# The format warnings are off as MinGW assumes printf() is from the old C runtime.
# -mno-ms-bitfields gives bitfields the same layout as on other platforms, which
# kitty depends on. The layouts of the structs in Python.h do not change with it.
sysroot=$PWD/build/windows/sysroot
logs=build/windows/survey
[[ $# -eq 0 ]] && rm -rf "$logs"
mkdir -p "$logs"
export PKG_CONFIG_LIBDIR=$sysroot/lib/pkgconfig
wrapped=$(python3 -c 'import setup; print(setup.wrapped_kittens())')
# The headers a normal build generates, needed by some of the files
[[ -f kitty/docs_ref_map_generated.h && -f kitty/launcher/cli-parser-data_generated.h ]] ||
    python3 -c 'import setup; setup.build_ref_map(); setup.build_cli_parser_specs()' || exit 1
read -ra deps < <(pkg-config --define-prefix --cflags python3 harfbuzz fribidi cairo-fc libpng lcms2 libcrypto libxxhash)
cflags=(
    -std=c11 -Wall -Wextra -Wno-missing-field-initializers -Wno-format -Wno-format-extra-args -fwrapv -pthread -mno-ms-bitfields -D_GNU_SOURCE -D_WIN32_WINNT=0x0A00 -DNDEBUG
    -D_FILE_OFFSET_BITS=64 -DPRIMARY_VERSION=4000 -DSECONDARY_VERSION=51 '-DXT_VERSION="0"'
    -include windows/compat/compat.h -Iwindows/compat -I. -Ikitty "${deps[@]}" -I"$sysroot/include"
)
check() {
    log=$logs/${1//\//_}.log
    local extra=() # as in get_source_specific_cflags() and get_source_specific_defines() in setup.py
    case $1 in
        kitty/simd-string-128.c) extra=(-msse4.2) ;;
        kitty/simd-string-256.c) extra=(-mavx2 -mno-vzeroupper) ;;
        kitty/simd-string-512.c) extra=(-mavx512f -mavx512bw -mavx512vl) ;;
        kitty/data-types.c) extra=('-DKITTY_VCS_REV="0"' '-DKITTY_VERSION_SUFFIX=""' "-DWRAPPED_KITTENS=\"$wrapped\"") ;;
    esac
    if x86_64-w64-mingw32-gcc "${cflags[@]}" "${extra[@]}" -fsyntax-only "$1" 2>"$log"; then
        echo "ok    $1"
    else
        echo "FAIL  $1: $(grep -c 'error:' "$log") errors, first: $(grep -m1 'error:' "$log" | sed 's/.*error: //' | cut -c1-100)"
    fi
}
if [[ $# -gt 0 ]]; then
    for f in "$@"; do
        check "$f"
        grep -E 'error|warning' "$logs/${f//\//_}.log"
    done
    exit 0
fi
# gpu/vulkan is not included as only the OpenGL driver is being ported
for f in kitty/*.c gpu/*.c gpu/opengl/*.c 3rdparty/ringbuf/ringbuf.c; do
    case $f in
        */macos_process_info.c | */egl.c | */glx.c | */systemd.c | */utmp.c | */desktop.c) ;; # not used on Windows
        *) [[ -f $f ]] && check "$f" ;;
    esac
done | sort | tee "$logs/summary.txt"
echo "$(grep -c '^ok' "$logs/summary.txt") of $(wc -l <"$logs/summary.txt") files compile"
