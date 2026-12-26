# Makefile - Tatra OS 0.2.0-Krivan-Preview FAT32 edition: kernel, tools,
# display driver, fixed VHD and 1.44 MiB install floppy.
#
# Run from MSYS2 (UCRT64) with clang/ld.lld and llvm-objcopy/objcopy on PATH:
#   make            # builds out/tatra-fat32.vhd and out/tatra-install-floppy.img
#   make verify     # static checks on both images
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

# Ring 3 tools. drivescan and modifydrive report and manage the drive table,
# the account tools handle users, and the rest are the shell utilities
# documented in README.md. The account aliases are separate files so the shell
# resolves them like every other command.
TOOLS := mem i cd mkdir mdir rm ls nohideplease yeshideplease tasks hello bye \
         say mode panic reboot shutdown help recovery time res color \
         drivertest displaytest fuck write playvideo sudo useradd newuser \
         adminadd passwd switchacc listacc userdel deluser delete drivescan modifydrive run
TOOL_BINS := $(addprefix out/norm/tools/,$(addsuffix .tat,$(TOOLS)))

# Plain-text Tatra Basic Script examples shipped on C: and mirrored on R:.
EXAMPLES := tutorial.txt snake.tbs pong.tbs breakout.tbs 3d.tbs
EXAMPLE_BINS := $(addprefix out/norm/exampletbs/,$(EXAMPLES))

KERNEL_SRC := $(filter-out src/core/shell.c,$(wildcard src/core/*.c)) \
              src/boot/entry.S src/core/vbe_tramp.S
SHELL_BIN  := out/sys/shell.tat
API_FILES  := out/sys/api/tat_api.tat out/sys/api/to_api.tat
DRIVERS    := out/sys/drivers/tbdg.to

# Clips are staged from src/videos; an empty folder is valid.
VIDEO_ALL   := $(wildcard src/videos/*)
VIDEO_SRC   := $(filter src/videos/%.avi,$(VIDEO_ALL))
VIDEO_EXTRA := $(filter-out src/videos/%.avi,$(foreach f,$(VIDEO_ALL),$(if $(filter .%,$(notdir $(f))),,$(f))))

ifneq ($(VIDEO_EXTRA),)
$(error src/videos/ may only contain .avi files: $(VIDEO_EXTRA))
endif

# Files whose bytes never change between boots. The manifest lists them with
# size and CRC32 so the boot check and auto repair know exactly what a healthy
# release looks like.
MANIFEST_SOURCES := boot/tboot.tat boot/config.inf sys/krnl.tat sys/shell.tat \
                    sys/api/tat_api.tat sys/api/to_api.tat \
                    sys/drivers/tbdg.to $(addprefix norm/tools/,$(addsuffix .tat,$(TOOLS))) \
                    $(addprefix norm/exampletbs/,$(EXAMPLES))

.PHONY: all images verify clean
all: images
images: out/tatra-fat32.vhd out/tatra-install-floppy.img

verify: out/tatra-fat32.vhd out/tatra-install-floppy.img tools/verify.py
	$(PYTHON) tools/verify.py out

# ---------------------------------------------------------------- kernel ----
out/sys/krnl.tat: $(KERNEL_SRC) src/include/*.h src/drivers/emergency_font.h kernel.ld
	@mkdir -p out/sys
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-T,kernel.ld -o out/krnl.elf $(KERNEL_SRC)
	"$(OBJCOPY)" -O binary out/krnl.elf $@
	rm -f out/krnl.elf
	@echo "kernel: $$(stat -c%s $@) bytes"

# ---------------------------------------------------------------- shell ----
out/sys/shell.tat: src/apps/shell.c src/tools/tool_runtime.c \
                   src/include/tat_api.h shell.ld
	@mkdir -p out/sys
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-T,shell.ld -o out/shell.elf \
	    src/apps/shell.c src/tools/tool_runtime.c
	"$(OBJCOPY)" -O binary out/shell.elf $@
	rm -f out/shell.elf
	@echo "shell: $$(stat -c%s $@) bytes"

# ----------------------------------------------------------------- tools ----
out/norm/exampletbs/%: src/norm/exampletbs/%
	@mkdir -p out/norm/exampletbs
	cp $< $@

out/norm/tools/%.tat: src/tools/tool_%.c src/tools/tool_runtime.c src/tools/tools_common.h src/include/tat_api.h app.ld
	@mkdir -p out/norm/tools
	$(CC) $(CFLAGS) $(TOOLINC) $(LDFLAGS) -Wl,-T,app.ld -o $@.elf \
	    src/tools/tool_$*.c src/tools/tool_runtime.c
	"$(OBJCOPY)" -O binary $@.elf $@
	rm -f $@.elf

# .tbs interpreter: run.tat links the lexer, parser, evaluator and OS builtins.
TBS_SRCS := src/tools/tool_run.c src/tools/tbs_lexer.c src/tools/tbs_parser.c \
            src/tools/tbs_eval.c src/tools/tbs_os.c src/tools/tool_runtime.c
out/norm/tools/run.tat: $(TBS_SRCS) src/tools/tbs.h src/tools/tools_common.h \
                        src/include/tat_api.h app.ld
	@mkdir -p out/norm/tools
	$(CC) $(CFLAGS) $(TOOLINC) $(LDFLAGS) -Wl,-T,app.ld -o $@.elf $(TBS_SRCS)
	"$(OBJCOPY)" -O binary $@.elf $@
	rm -f $@.elf

# ---------------------------------------------------------------- driver ----
out/sys/drivers/tbdg.to: src/drivers/tbdg.c src/drivers/emergency_font.h \
                         src/include/to_api.h driver.ld
	@mkdir -p out/sys/drivers
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-T,driver.ld -o out/tbdg.elf src/drivers/tbdg.c
	"$(OBJCOPY)" -O binary out/tbdg.elf $@
	rm -f out/tbdg.elf
	@echo "driver: $$(stat -c%s $@) bytes"

# --------------------------------------------------------------- videos ----
# src/videos is synced to out/videos while the archive is built. Anything
# that is not a readable RIFF AVI stops the build.
out/vfs/archive.bin: out/boot/config.inf $(API_FILES) $(DRIVERS) \
                     $(TOOL_BINS) $(EXAMPLE_BINS) src/videos $(VIDEO_SRC) \
                     tools/stage_videos.py tools/check_video.py \
                     out/boot/tboot.tat out/sys/krnl.tat out/sys/manifest.txt \
                     out/recovery.tat tools/mkfs.py
	@mkdir -p out/vfs
	$(PYTHON) tools/stage_videos.py src/videos out/videos
	$(PYTHON) tools/mkfs.py out --out $@

# ------------------------------------------------------- system metadata ----
# The API contracts ship as compiled flat binary modules, not header text.
# Their first bytes are the binary descriptor validated by the kernel.
out/sys/api/tat_api.tat: src/api/tat_api_module.c src/include/api_module.h \
                         src/include/tat_api.h module.ld
	@mkdir -p out/sys/api
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-T,module.ld -o out/tat_api_module.elf \
	    src/api/tat_api_module.c
	"$(OBJCOPY)" -O binary out/tat_api_module.elf $@
	rm -f out/tat_api_module.elf
	@echo "api module: tat_api.tat $$(stat -c%s $@) bytes"

out/sys/api/to_api.tat: src/api/to_api_module.c src/include/api_module.h \
                        src/include/to_api.h module.ld
	@mkdir -p out/sys/api
	$(CC) $(CFLAGS) $(LDFLAGS) -Wl,-T,module.ld -o out/to_api_module.elf \
	    src/api/to_api_module.c
	"$(OBJCOPY)" -O binary out/to_api_module.elf $@
	rm -f out/to_api_module.elf
	@echo "api module: to_api.tat $$(stat -c%s $@) bytes"

out/boot/config.inf: src/boot/config.inf
	@mkdir -p out/boot
	cp $< $@

out/sys/manifest.txt: tools/make_manifest.py $(addprefix out/,$(MANIFEST_SOURCES))
	@mkdir -p out/sys
	$(PYTHON) tools/make_manifest.py out $(MANIFEST_SOURCES)

# The on-disk recovery gate is derived from the staged R: release files.
out/recovery.tat: out/boot/config.inf out/boot/tboot.tat out/sys/krnl.tat \
                  out/sys/shell.tat $(API_FILES) $(DRIVERS) $(TOOL_BINS) \
                  $(EXAMPLE_BINS) out/sys/manifest.txt tools/recovery_bundle.py
	$(PYTHON) tools/recovery_bundle.py out --out $@

# ------------------------------------------------------------------ boot ----
# Neither stage is built from the kernel's size. Stage 1 loads stage 2 from
# the stage-2 header word (patched by tools/mkstage2.py after linking), and
# stage 2 finds the kernel, the install archive and the recovery kernel by
# name on disk through the FAT32 root.
out/boot/boot.bin: src/boot/boot_sector.S boot.ld
	@mkdir -p out/boot
	@set -e; \
	$(CC) $(CFLAGS) -c src/boot/boot_sector.S -o out/boot/boot.o; \
	$(CC) $(ARCH) $(LDFLAGS) -Wl,-T,boot.ld -o out/boot/boot.elf out/boot/boot.o; \
	"$(OBJCOPY)" -O binary out/boot/boot.elf $@; \
	rm -f out/boot/boot.o out/boot/boot.elf; \
	test $$(stat -c%s $@) -eq 512 || (echo "stage 1 is not 512 bytes"; exit 1)

out/boot/tboot.tat: src/boot/tboot.S stage2.ld tools/mkstage2.py
	@mkdir -p out/boot
	@set -e; \
	$(CC) $(CFLAGS) -c src/boot/tboot.S -o out/boot/tboot.o; \
	$(CC) $(ARCH) $(LDFLAGS) -Wl,-T,stage2.ld -o out/boot/tboot.elf out/boot/tboot.o; \
	"$(OBJCOPY)" -O binary out/boot/tboot.elf $@; \
	rm -f out/boot/tboot.o out/boot/tboot.elf; \
	$(PYTHON) tools/mkstage2.py $@

# ----------------------------------------------------------------- images ---
out/tatra-fat32.vhd: out/boot/boot.bin out/boot/tboot.tat out/sys/krnl.tat \
                     out/vfs/archive.bin out/recovery.tat tools/mkfat32.py
	$(PYTHON) tools/mkfat32.py out --out $@

out/tatra-install-floppy.img: out/boot/boot.bin out/boot/tboot.tat \
                              out/sys/krnl.tat out/vfs/archive.bin \
                              out/recovery.tat tools/mkfloppy.py
	$(PYTHON) tools/mkfloppy.py out

clean:
	rm -rf out
