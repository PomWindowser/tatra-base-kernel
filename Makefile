# Makefile - Tatra Base Kernel 0.1.0 kernel, tools, driver and 1.44 MiB floppy.
#
# Run from MSYS2 (UCRT64) with clang, ld.lld and llvm-objcopy/objcopy on PATH:
#   export PATH="/c/Program Files/clang+llvm-23.1.4-x86_64-pc-windows-msvc/bin:/c/msys64/ucrt64/bin:$PATH"
#   make            # everything, including out/krnl-floppy.img
#   make clean
#
# Author: PomWindowser, 2026

CC      := clang
OBJCOPY := $(shell command -v llvm-objcopy 2>/dev/null || command -v objcopy 2>/dev/null || echo llvm-objcopy)
PYTHON  := python

ARCH    := --target=i686-elf
CFLAGS  := $(ARCH) -std=gnu11 -ffreestanding -nostdlib -fno-pic -fno-pie \
           -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -mno-80387 -msoft-float \
           -fno-stack-protector -fno-asynchronous-unwind-tables -fno-unwind-tables \
           -O2 -Wall -Wextra -Isrc/include -Isrc/drivers
TOOLINC := -Isrc/tools
LDFLAGS := -nostdlib -fuse-ld=lld

TOOLS := mem i cd mkdir mdir rm ls nohideplease yeshideplease tasks hello bye \
         say mode panic reboot shutdown help recovery time res color \
         drivertest displaytest
TOOL_BINS := $(addprefix out/norm/tools/,$(addsuffix .tat,$(TOOLS)))

KERNEL_SRC := $(wildcard src/core/*.c) src/boot/entry.S src/core/vbe_tramp.S
API_FILES  := out/sys/api/tat_api.tat out/sys/api/to_api.tat
MIRROR_FILES := $(patsubst out/%,out/rf/%,out/boot/config.tat $(API_FILES) \
                out/sys/drivers/tbdg.to $(TOOL_BINS))

.PHONY: all floppy clean verify
all: floppy
floppy: out/krnl-floppy.img

verify: out/krnl-floppy.img tools/verify.py
	$(PYTHON) tools/verify.py out

# ---------------------------------------------------------------- kernel ----
out/sys/krnl.tat: $(KERNEL_SRC) src/include/*.h src/drivers/emergency_font.h kernel.ld
	@mkdir -p out/sys
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-T,kernel.ld -o out/krnl.elf $(KERNEL_SRC)
	$(OBJCOPY) -O binary out/krnl.elf $@
	rm -f out/krnl.elf
	@echo "kernel: $$(stat -c%s $@) bytes"

# ----------------------------------------------------------------- tools ----
out/norm/tools/%.tat: src/tools/tool_%.c src/tools/tool_runtime.c src/tools/tools_common.h app.ld
	@mkdir -p out/norm/tools
	$(CC) $(CFLAGS) $(TOOLINC) $(LDFLAGS) -Wl,-T,app.ld -o $@.elf \
	    src/tools/tool_$*.c src/tools/tool_runtime.c
	$(OBJCOPY) -O binary $@.elf $@
	rm -f $@.elf

# ---------------------------------------------------------------- driver ----
out/sys/drivers/tbdg.to: src/drivers/tbdg.c src/drivers/emergency_font.h \
                         src/include/to_api.h driver.ld
	@mkdir -p out/sys/drivers
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-T,driver.ld -o out/tbdg.elf src/drivers/tbdg.c
	$(OBJCOPY) -O binary out/tbdg.elf $@
	rm -f out/tbdg.elf

# ------------------------------------------------------- system metadata ----
out/sys/api/tat_api.tat: src/include/tat_api.h
	@mkdir -p out/sys/api
	cp $< $@

out/sys/api/to_api.tat: src/include/to_api.h
	@mkdir -p out/sys/api
	cp $< $@

out/boot/config.tat: src/boot/config.tat
	@mkdir -p out/boot
	cp $< $@

# The recovery mirror is built from the same artefacts, then packed as
# independent bytes by mkfs.py so C:/rf survives damage to the live copy.
out/rf/%: out/%
	@mkdir -p $(dir $@)
	cp $< $@

# --------------------------------------------------------------- archive ----
out/vfs/archive.bin: out/boot/config.tat $(API_FILES) out/sys/drivers/tbdg.to \
                     $(TOOL_BINS) $(MIRROR_FILES) out/boot/tboot.tat \
                     out/sys/krnl.tat tools/mkfs.py
	@mkdir -p out/vfs
	$(PYTHON) tools/mkfs.py out --out $@

# ------------------------------------------------------------------ boot ----
# Stage 1 and stage 2 are assembled after the kernel and archive exist, because
# both need the sector counts baked into their immediate operands.
out/boot/boot.bin: src/boot/boot_sector.S boot.ld out/sys/krnl.tat out/vfs/archive.bin
	@mkdir -p out/boot
	@set -e; \
	ks=$$(( ($$(stat -c%s out/sys/krnl.tat) + 511) / 512 )); \
	as=$$(( ($$(stat -c%s out/vfs/archive.bin) + 511) / 512 )); \
	echo "layout: kernel $$ks sectors, archive $$as sectors"; \
	$(CC) $(CFLAGS) -DKERNEL_SECTORS=$$ks -DARCHIVE_SECTORS=$$as -c src/boot/boot_sector.S -o out/boot/boot.o; \
	$(CC) $(ARCH) $(LDFLAGS) -Wl,-T,boot.ld -o out/boot/boot.elf out/boot/boot.o; \
	$(OBJCOPY) -O binary out/boot/boot.elf $@; \
	rm -f out/boot/boot.o out/boot/boot.elf; \
	test $$(stat -c%s $@) -eq 512 || (echo "stage 1 is not 512 bytes"; exit 1)

out/boot/tboot.tat: src/boot/tboot.S stage2.ld out/sys/krnl.tat
	@mkdir -p out/boot
	@set -e; \
	ks=$$(( ($$(stat -c%s out/sys/krnl.tat) + 511) / 512 )); \
	sz=$$(stat -c%s out/sys/krnl.tat); \
	$(CC) $(CFLAGS) -DKERNEL_SECTORS=$$ks -DKERNEL_SIZE=$$sz -c src/boot/tboot.S -o out/boot/tboot.o; \
	$(CC) $(ARCH) $(LDFLAGS) -Wl,-T,stage2.ld -o out/boot/tboot.elf out/boot/tboot.o; \
	$(OBJCOPY) -O binary out/boot/tboot.elf $@; \
	rm -f out/boot/tboot.o out/boot/tboot.elf; \
	$(PYTHON) tools/pad.py 8192 $@

# ---------------------------------------------------------------- floppy ----
out/krnl-floppy.img: out/boot/boot.bin out/boot/tboot.tat out/sys/krnl.tat \
                     out/vfs/archive.bin tools/mkimage.py
	$(PYTHON) tools/mkimage.py out

clean:
	rm -rf out
