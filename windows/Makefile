# Cross compiles the Windows only tools with MinGW-w64, output goes in build/windows
CC = x86_64-w64-mingw32-gcc
CFLAGS = -std=c17 -O2 -Wall -Wextra -Wno-cast-function-type -municode -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A00000C
OUT = ../build/windows

all: $(OUT)/conpty-probe.exe $(OUT)/compat-test.exe $(OUT)/win32-test.exe $(OUT)/pty-test.exe $(OUT)/window-test.exe

$(OUT)/%.exe: %.c Makefile
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -static -o $@ $<

$(OUT)/compat-test.exe: compat/test.c compat/compat.c $(wildcard compat/*.h compat/sys/*.h) Makefile
	mkdir -p $(OUT)
	$(CC) $(filter-out -municode,$(CFLAGS)) -D_FILE_OFFSET_BITS=64 -Icompat -static -o $@ compat/test.c compat/compat.c -lbcrypt

$(OUT)/win32-test.exe: win32-test.c ../kitty/win32.c ../kitty/win32.h $(wildcard compat/*.h compat/sys/*.h) Makefile
	mkdir -p $(OUT)
	$(CC) $(filter-out -municode,$(CFLAGS)) -D_FILE_OFFSET_BITS=64 -include compat/compat.h -Icompat -static -o $@ win32-test.c ../kitty/win32.c -lshell32

$(OUT)/pty-test.exe: pty-test.c Makefile
	mkdir -p $(OUT)
	$(CC) $(filter-out -municode,$(CFLAGS)) -static -o $@ $<

# Parts of kitty, compiled the same way as they will be for kitty itself. The
# warnings about formats are because MinGW assumes printf() is from the old C runtime.
WINDOW_SOURCES = $(addprefix ../glfw/,init.c input.c monitor.c vulkan.c monotonic.c window.c backend_utils.c \
	posix_thread.c null_joystick.c momentum-scroll.c win32_init.c win32_monitor.c win32_window.c win32_clipboard.c) \
	../gpu/opengl/driver.c ../gpu/opengl/gl-wrapper.c ../gpu/opengl/wgl.c compat/compat.c

$(OUT)/window-test.exe: window-test.c $(WINDOW_SOURCES) $(wildcard ../glfw/*.h ../gpu/*.h ../gpu/opengl/*.h compat/*.h compat/sys/*.h) Makefile
	mkdir -p $(OUT)
	$(CC) $(filter-out -municode,$(CFLAGS)) -Wno-missing-field-initializers -Wno-format -Wno-format-extra-args \
		-mno-ms-bitfields -D_FILE_OFFSET_BITS=64 -D_GLFW_WIN32 -include compat/compat.h -Icompat -I.. -I../glfw \
		-static -o $@ window-test.c $(WINDOW_SOURCES) -lgdi32 -limm32 -ldwmapi -lbcrypt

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

clean:
	rm -f $(OUT)/*.exe

.PHONY: all probe window-test clean
