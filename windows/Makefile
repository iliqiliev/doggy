# Cross compiles the Windows only tools with MinGW-w64, output goes in build/windows
CC = x86_64-w64-mingw32-gcc
CFLAGS = -std=c17 -O2 -Wall -Wextra -Wno-cast-function-type -municode -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A00000C
OUT = ../build/windows

all: $(OUT)/conpty-probe.exe $(OUT)/compat-test.exe $(OUT)/win32-test.exe $(OUT)/pty-test.exe $(OUT)/window-test.exe

$(OUT)/%.exe: %.c Makefile
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -static -o $@ $<

# The manifest that makes UTF-8 the code page of kitty's programs
$(OUT)/utf8.res.o: utf8.rc utf8.manifest
	mkdir -p $(OUT)
	x86_64-w64-mingw32-windres -O coff -o $@ utf8.rc

$(OUT)/compat-test.exe: compat/test.c compat/compat.c $(OUT)/utf8.res.o $(wildcard compat/*.h compat/sys/*.h) Makefile
	mkdir -p $(OUT)
	$(CC) $(filter-out -municode,$(CFLAGS)) -D_FILE_OFFSET_BITS=64 -Icompat -static -o $@ compat/test.c compat/compat.c $(OUT)/utf8.res.o -lbcrypt

$(OUT)/win32-test.exe: win32-test.c ../kitty/win32.c ../kitty/win32.h $(wildcard compat/*.h compat/sys/*.h) Makefile
	mkdir -p $(OUT)
	$(CC) $(filter-out -municode,$(CFLAGS)) -D_FILE_OFFSET_BITS=64 -include compat/compat.h -Icompat -static -o $@ win32-test.c ../kitty/win32.c -lshell32 -lole32 -luuid -lwinmm -lntdll

$(OUT)/pty-test.exe: pty-test.c Makefile
	mkdir -p $(OUT)
	$(CC) $(filter-out -municode,$(CFLAGS)) -static -o $@ $<

# Parts of kitty, compiled the same way as they will be for kitty itself. The
# warnings about formats are because MinGW assumes printf() is from the old C runtime.
WINDOW_SOURCES = $(addprefix ../glfw/,init.c input.c monitor.c vulkan.c monotonic.c window.c backend_utils.c \
	posix_thread.c null_joystick.c momentum-scroll.c win32_init.c win32_monitor.c win32_window.c win32_clipboard.c win32_dnd.c) \
	../gpu/opengl/driver.c ../gpu/opengl/gl-wrapper.c ../gpu/opengl/wgl.c compat/compat.c

$(OUT)/window-test.exe: window-test.c $(WINDOW_SOURCES) $(wildcard ../glfw/*.h ../gpu/*.h ../gpu/opengl/*.h compat/*.h compat/sys/*.h) Makefile
	mkdir -p $(OUT)
	$(CC) $(filter-out -municode,$(CFLAGS)) -Wno-missing-field-initializers -Wno-format -Wno-format-extra-args \
		-mno-ms-bitfields -D_FILE_OFFSET_BITS=64 -D_GLFW_WIN32 -include compat/compat.h -Icompat -I.. -I../glfw \
		-static -o $@ window-test.c $(WINDOW_SOURCES) -lgdi32 -limm32 -ldwmapi -lbcrypt -lole32 -luuid -lwinmm

# The modules kitty loads at runtime, see glfw_path() and gpu_driver_path() in
# kitty/constants.py. The OpenGL driver looks for Mesa, for software rendering,
# in a mesa folder next to it.
GLFW_WIN32_SOURCES = $(filter ../glfw/%,$(WINDOW_SOURCES)) compat/compat.c
OPENGL_SOURCES = $(filter ../gpu/%,$(WINDOW_SOURCES)) compat/compat.c
MODULE_CFLAGS = $(filter-out -municode,$(CFLAGS)) -g -Wno-missing-field-initializers -Wno-format -Wno-format-extra-args \
	-mno-ms-bitfields -fvisibility=hidden -D_FILE_OFFSET_BITS=64 -include compat/compat.h -Icompat -I..

$(OUT)/kitty/glfw-win32.dll: $(GLFW_WIN32_SOURCES) $(wildcard ../glfw/*.h compat/*.h compat/sys/*.h) Makefile
	@mkdir -p $(dir $@)
	$(CC) $(MODULE_CFLAGS) -D_GLFW_WIN32 -D_GLFW_BUILD_DLL -I../glfw -shared -static -o $@ $(GLFW_WIN32_SOURCES) \
		-lgdi32 -limm32 -ldwmapi -lbcrypt -lole32 -luuid -lwinmm

$(OUT)/kitty/opengl.dll: $(OPENGL_SOURCES) $(wildcard ../gpu/*.h ../gpu/opengl/*.h compat/*.h compat/sys/*.h) Makefile
	@mkdir -p $(dir $@)
	$(CC) $(MODULE_CFLAGS) -shared -static -o $@ $(OPENGL_SOURCES) -lgdi32 -lbcrypt

modules: $(OUT)/kitty/glfw-win32.dll $(OUT)/kitty/opengl.dll

# With Mesa for software rendering, if fetch-deps.py mesa was run
window-test: $(OUT)/window-test.exe
	rm -f $(OUT)/window-test.zip
	cd $(OUT) && python3 -m zipfile -c window-test.zip window-test.exe $(if $(wildcard $(OUT)/mesa),mesa/)

# Everything needed to run the probe on Windows, needs the files from fetch-deps.py
probe: $(OUT)/conpty-probe.exe
	rm -rf $(OUT)/conpty-probe $(OUT)/conpty-probe.zip
	mkdir -p $(OUT)/conpty-probe
	cp -r $(OUT)/conpty $< $(OUT)/conpty-probe
	cd $(OUT) && python3 -m zipfile -c conpty-probe.zip conpty-probe/

# kitty's C extension module, needs fetch-deps.py. The flags are those of
# setup.py, the generated headers come from it too.
SYSROOT = $(abspath $(OUT)/sysroot)
PKG_CONFIG = PKG_CONFIG_LIBDIR=$(SYSROOT)/lib/pkgconfig pkg-config --define-prefix
KITTY_PKGS = python3-embed harfbuzz fribidi cairo-fc libbrotlidec libpng lcms2 libcrypto libxxhash fontconfig freetype2 zlib gnurx
KITTY_VERSION := $(shell cd .. && python3 -c 'import setup; print(*setup.version)')
space := $(subst ,, )
# GCC aligns the stack to only 16 bytes on Windows, yet uses aligned moves for
# the 32 and 64 byte vectors of AVX it puts there, which crash, see
# https://gcc.gnu.org/bugzilla/show_bug.cgi?id=54412 The assembler makes
# all such moves unaligned, which are as fast for aligned data.
KITTY_CFLAGS = -Wa,-muse-unaligned-vector-move -std=c11 -O2 -g -Wall -Wextra -Wno-missing-field-initializers -Wno-format -Wno-format-extra-args -Wstrict-prototypes \
	-fwrapv -pthread -mno-ms-bitfields -fvisibility=hidden -D_GNU_SOURCE -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A00000C -DNDEBUG \
	-D_FILE_OFFSET_BITS=64 -DBASE64_STATIC_DEFINE -include compat/compat.h -Icompat -I.. -I../kitty -I../3rdparty/base64 \
	$(shell $(PKG_CONFIG) --cflags $(KITTY_PKGS)) -I$(SYSROOT)/include
KITTY_LIBS = $(shell $(PKG_CONFIG) --libs $(KITTY_PKGS)) -lgdi32 -lbcrypt -lshell32 -lole32 -luuid -lws2_32 -lwinmm -lntdll
KITTY_SOURCES = $(filter-out $(addprefix ../kitty/,desktop.c macos_process_info.c), $(wildcard ../kitty/*.c)) \
	../3rdparty/ringbuf/ringbuf.c $(wildcard ../3rdparty/base64/lib/arch/*/codec.c) \
	../3rdparty/base64/lib/tables/tables.c ../3rdparty/base64/lib/codec_choose.c ../3rdparty/base64/lib/lib.c
KITTY_OBJECTS = $(patsubst ../%.c,$(OUT)/obj/%.o,$(KITTY_SOURCES)) $(OUT)/obj/kitty/vt-parser-dump.o $(OUT)/obj/compat.o
GENERATED = ../kitty/docs_ref_map_generated.h ../kitty/launcher/cli-parser-data_generated.h

# Regenerated when their sources change, touched as setup.py leaves unchanged files as they are
$(GENERATED): ../setup.py ../kitty/simple_cli_definitions.py $(wildcard ../docs/*.rst ../docs/kittens/*.rst)
	cd .. && python3 -c 'import setup; setup.build_ref_map(); setup.build_cli_parser_specs()'
	touch $(GENERATED)

$(OUT)/obj/%.o: ../%.c $(wildcard ../kitty/*.h ../kitty/launcher/*.h compat/*.h compat/sys/*.h) $(GENERATED) Makefile
	@mkdir -p $(dir $@)
	$(CC) $(KITTY_CFLAGS) $(EXTRA) -c -o $@ $<

$(OUT)/obj/kitty/vt-parser-dump.o: ../kitty/vt-parser.c $(wildcard ../kitty/*.h) Makefile
	@mkdir -p $(dir $@)
	$(CC) $(KITTY_CFLAGS) -DDUMP_COMMANDS -c -o $@ $<

$(OUT)/obj/compat.o: compat/compat.c $(wildcard compat/*.h compat/sys/*.h) Makefile
	@mkdir -p $(dir $@)
	$(CC) $(KITTY_CFLAGS) -c -o $@ $<

# As in get_source_specific_cflags() and get_source_specific_defines() of setup.py
$(OUT)/obj/kitty/simd-string-128.o: EXTRA = -fopenmp-simd -DSIMDE_ENABLE_OPENMP -msse4.2
$(OUT)/obj/kitty/simd-string-256.o: EXTRA = -fopenmp-simd -DSIMDE_ENABLE_OPENMP -mavx2 -mno-vzeroupper
$(OUT)/obj/kitty/simd-string-512.o: EXTRA = -mavx512f -mavx512bw -mavx512vl -mno-vzeroupper
$(OUT)/obj/kitty/data-types.o: EXTRA = -DKITTY_VCS_REV='"$(shell git rev-parse HEAD)"' -DKITTY_VERSION_SUFFIX='""' \
	-DWRAPPED_KITTENS='"$(shell cd .. && python3 -c 'import setup; print(setup.wrapped_kittens())')"'
$(OUT)/obj/kitty/screen.o: EXTRA = -DPRIMARY_VERSION=$(shell echo $$(( 4000 + $(word 1,$(KITTY_VERSION)) ))) \
	-DSECONDARY_VERSION=$(word 2,$(KITTY_VERSION)) -DXT_VERSION='"$(subst $(space),.,$(KITTY_VERSION))"'
$(OUT)/obj/3rdparty/base64/%.o: EXTRA = -DHAVE_AVX512=0 -DHAVE_NEON32=0 -DHAVE_NEON64=0 -DHAVE_SSSE3=0 \
	-DHAVE_AVX2=1 -DHAVE_AVX=1 -DHAVE_SSE42=1 -DHAVE_SSE41=1 -DHAVE_SSE3=1
$(OUT)/obj/3rdparty/base64/lib/arch/sse41/codec.o: EXTRA += -msse4.1
$(OUT)/obj/3rdparty/base64/lib/arch/sse42/codec.o: EXTRA += -msse4.2
$(OUT)/obj/3rdparty/base64/lib/arch/avx/codec.o: EXTRA += -mavx
$(OUT)/obj/3rdparty/base64/lib/arch/avx2/codec.o: EXTRA += -mavx2

$(OUT)/kitty/fast_data_types.pyd: $(KITTY_OBJECTS)
	@mkdir -p $(dir $@)
	$(CC) -shared -pthread -o $@ $(KITTY_OBJECTS) $(KITTY_LIBS)

# The C extension of the transfer kitten, which kitty uses too, as compile_kittens() in setup.py builds it
RSYNC_SOURCES = $(wildcard ../kittens/transfer/*.c)
$(OUT)/kittens/transfer/rsync.pyd: $(RSYNC_SOURCES) $(wildcard ../kittens/transfer/*.h ../kitty/*.h compat/*.h) Makefile
	@mkdir -p $(dir $@)
	$(CC) $(KITTY_CFLAGS) -shared -pthread -o $@ $(RSYNC_SOURCES) $(shell $(PKG_CONFIG) --libs python3-embed libxxhash)

fast_data_types: $(OUT)/kitty/fast_data_types.pyd $(OUT)/kittens/transfer/rsync.pyd

# The launcher, which runs kitty's Python code from ../lib/kitty, the layout of
# kitty's Linux packages. Python finds its standard library in ../lib/python3.x
# from the location of the executable. kitty.exe is a GUI program, so that no
# console window is created for it, see attach_to_parent_console(). kitty.com is
# the same as a console program, which shells wait for, run for kitty typed in a
# shell, as .com comes before .exe in PATHEXT.
LAUNCHER_SOURCES = $(addprefix ../kitty/launcher/,main.c single-instance.c cmdline.c) ../kitty/win32-sockets.c
$(OUT)/kitty.ico: make-icon.py ../logo/kitty.png ../logo/kitty-128.png
	python3 make-icon.py $@ ../logo/kitty.png ../logo/kitty-128.png

$(OUT)/kitty.res.o: kitty.rc utf8.manifest $(OUT)/kitty.ico Makefile
	x86_64-w64-mingw32-windres -O coff -I$(OUT) -DKITTY_VERSION_MAJOR=$(word 1,$(KITTY_VERSION)) \
		-DKITTY_VERSION_MINOR=$(word 2,$(KITTY_VERSION)) -DKITTY_VERSION_PATCH=$(word 3,$(KITTY_VERSION)) \
		-DKITTY_VERSION_STRING='\"$(subst $(space),.,$(KITTY_VERSION))\"' -o $@ kitty.rc

# As on the other platforms, unused parameters such as envp of main() are fine
LAUNCHER_BUILD = $(CC) $(KITTY_CFLAGS) -Wno-unused-parameter -DWRAPPED_KITTENS='" $(shell cd .. && python3 -c 'import setup; print(setup.wrapped_kittens())') "' \
		-DKITTY_VERSION='"$(subst $(space),.,$(KITTY_VERSION))"' -DKITTY_LIB_PATH='"../lib/kitty"' \
		-o $@ $(LAUNCHER_SOURCES) $(OUT)/obj/compat.o $(OUT)/kitty.res.o $(shell $(PKG_CONFIG) --libs python3-embed libxxhash) -lbcrypt -lws2_32
LAUNCHER_DEPS = $(LAUNCHER_SOURCES) $(wildcard ../kitty/launcher/*.h) $(OUT)/obj/compat.o $(OUT)/kitty.res.o $(GENERATED) Makefile

$(OUT)/kitty.exe: $(LAUNCHER_DEPS)
	$(LAUNCHER_BUILD) -mwindows

$(OUT)/kitty.com: $(LAUNCHER_DEPS)
	$(LAUNCHER_BUILD) -mconsole -DKITTY_CONSOLE_LAUNCHER

launcher: $(OUT)/kitty.exe $(OUT)/kitty.com

# kitty-slangc, which compiles kitty's shaders, with the DLLs of shader-slang
# from python3 windows/fetch-deps.py slang next to it. The slang API is COM
# style, so it can be used from the MSVC built DLLs, loaded at runtime.
SLANG = $(OUT)/slang
SLANGC_DIR = $(OUT)/kitty/launcher
SLANG_DLLS = slang-compiler.dll slang-glslang.dll slang-glsl-module.dll
$(SLANGC_DIR)/kitty-slangc.exe: ../kitty/launcher/slangc.cpp $(OUT)/utf8.res.o Makefile
	@mkdir -p $(dir $@)
	x86_64-w64-mingw32-g++ -std=c++17 -O2 -Wall -Wextra -isystem $(SLANG)/include -static -s -o $@ $< $(OUT)/utf8.res.o
	cp $(addprefix $(SLANG)/,$(SLANG_DLLS)) $(SLANGC_DIR)/

slangc: $(SLANGC_DIR)/kitty-slangc.exe

# kitten, the Go half of kitty. Its Go code is generated with kitty itself, so
# go-code needs the bundle, see bundle.py.
go-code:
	cd .. && WINEDEBUG=-all wine build/windows/bundle/kitty/bin/kitty.exe +launch windows/gen-go-code.py

kitten:
	python3 build-kitten.py

clean:
	rm -f $(OUT)/*.exe $(KITTY_OBJECTS) $(OUT)/kitty/fast_data_types.pyd $(SLANGC_DIR)/kitty-slangc.exe $(OUT)/kitty/glfw-win32.dll $(OUT)/kitty/opengl.dll

.PHONY: all probe window-test fast_data_types slangc modules launcher go-code kitten clean
