# Cross compiles the Windows only tools with MinGW-w64, output goes in build/windows
CC = x86_64-w64-mingw32-gcc
CFLAGS = -std=c17 -O2 -Wall -Wextra -Wno-cast-function-type -municode -D_WIN32_WINNT=0x0A00 -DNTDDI_VERSION=0x0A00000C
OUT = ../build/windows

all: $(OUT)/conpty-probe.exe $(OUT)/compat-test.exe

$(OUT)/%.exe: %.c Makefile
	mkdir -p $(OUT)
	$(CC) $(CFLAGS) -static -o $@ $<

$(OUT)/compat-test.exe: compat/test.c compat/compat.c $(wildcard compat/*.h compat/sys/*.h) Makefile
	mkdir -p $(OUT)
	$(CC) $(filter-out -municode,$(CFLAGS)) -D_FILE_OFFSET_BITS=64 -Icompat -static -o $@ compat/test.c compat/compat.c -lbcrypt

# Everything needed to run the probe on Windows, needs the files from fetch-deps.py
probe: $(OUT)/conpty-probe.exe
	rm -rf $(OUT)/conpty-probe $(OUT)/conpty-probe.zip
	mkdir -p $(OUT)/conpty-probe
	cp -r $(OUT)/conpty $< $(OUT)/conpty-probe
	cd $(OUT) && python3 -m zipfile -c conpty-probe.zip conpty-probe/

clean:
	rm -f $(OUT)/*.exe

.PHONY: all probe clean
