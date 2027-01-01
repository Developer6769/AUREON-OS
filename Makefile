# AUREON OS top-level Makefile.
#
# Builds the kernel ELF, assembles a UEFI-bootable ISO with Limine, and runs or
# tests it under QEMU with OVMF (UEFI firmware). Requires GNU Make 4.x and the
# tools listed in docs/BUILDING.md. Run `make help` for the available targets.

.DEFAULT_GOAL := all
.DELETE_ON_ERROR:
.SUFFIXES:

# ---------------------------------------------------------------------------
# Toolchain
# ---------------------------------------------------------------------------
# Clang is a cross-compiler out of the box: --target selects a bare-metal ELF
# target with no host OS or C library assumptions, so no custom-built
# x86_64-elf-gcc is required to get started.
CC           := clang
NASM         := nasm
LD           := ld.lld
CLANG_FORMAT := clang-format
XORRISO      := xorriso
QEMU         := qemu-system-x86_64
PYTHON       := python3
HOST_CC      := cc

TARGET_TRIPLE := x86_64-unknown-none-elf

# ---------------------------------------------------------------------------
# Paths
# ---------------------------------------------------------------------------
BUILD_DIR  := build
OBJ_DIR    := $(BUILD_DIR)/obj
ISO_ROOT   := $(BUILD_DIR)/iso_root
SELFTEST_DIR := $(BUILD_DIR)/selftest
DEPS_DIR   := third_party
DEPS_STAMP := $(DEPS_DIR)/.fetched

KERNEL_ELF := $(BUILD_DIR)/aureon-kernel.elf
ISO_IMAGE  := $(BUILD_DIR)/aureon-os.iso
LINKER_SCRIPT := arch/x86_64/linker.ld
LIMINE_CONF   := boot/limine.conf

# UEFI firmware for QEMU (Ubuntu/Debian `ovmf` package paths). CODE is
# read-only; VARS is the writable NVRAM store, so each run uses a copy.
OVMF_CODE ?= /usr/share/OVMF/OVMF_CODE_4M.fd
OVMF_VARS ?= /usr/share/OVMF/OVMF_VARS_4M.fd
OVMF_VARS_COPY := $(BUILD_DIR)/ovmf_vars.fd

# ---------------------------------------------------------------------------
# Sources
# ---------------------------------------------------------------------------
# Listed explicitly (not globbed) so adding a file to the build is a deliberate,
# reviewable change.
KERNEL_SRCS := \
	kernel/main.c \
	kernel/panic.c \
	kernel/cmdline.c \
	kernel/selftest.c \
	kernel/ui/shell.c \
	kernel/ui/edit.c \
	kernel/sched/sched.c \
	kernel/process/users.c \
	kernel/fs/vfs.c \
	kernel/fs/mount.c \
	kernel/fs/vfs_ram.c \
	kernel/fs/vfs_disk.c \
	kernel/fs/vfs_made.c \
	kernel/fs/procfs.c \
	kernel/fs/devfs.c \
	kernel/fs/boot_files.c \
	kernel/ui/desktop.c \
	kernel/ui/screen.c \
	kernel/net/net.c \
	kernel/net/tcp.c \
	kernel/process/process.c \
	kernel/process/pipe.c \
	kernel/sched/waitq.c \
	kernel/fs/block.c \
	kernel/process/syscall.c \
	kernel/process/usercopy.c \
	kernel/process/programs.c \
	kernel/power/power.c \
	kernel/random.c \
	kernel/power/battery.c \
	kernel/power/acpi.c \
	kernel/ui/console.c \
	arch/x86_64/gdt.c \
	arch/x86_64/tss.c \
	arch/x86_64/smp.c \
	arch/x86_64/idt.c \
	arch/x86_64/pic.c \
	arch/x86_64/irq.c \
	arch/x86_64/lapic.c \
	arch/x86_64/ioapic.c \
	arch/x86_64/exceptions.c \
	drivers/input/i8042.c \
	drivers/input/keyboard.c \
	drivers/input/mouse.c \
	drivers/input/scancode.c \
	drivers/pci/pci.c \
	drivers/pci/iommu.c \
	drivers/pci/pci_class.c \
	drivers/rtc/rtc.c \
	drivers/rtc/rtc_decode.c \
	arch/x86_64/cpuid_decode.c \
	drivers/serial/uart16550.c \
	drivers/net/e1000.c \
	drivers/net/virtio_net.c \
	drivers/net/nic.c \
	drivers/storage/ahci.c \
	drivers/storage/nvme.c \
	drivers/timer/pit.c \
	drivers/usb/hid.c \
	drivers/usb/xhci.c \
	drivers/video/fb_console.c \
	drivers/video/font.c \
	drivers/video/framebuffer.c \
	drivers/video/text_grid.c \
	mm/memmap.c \
	mm/page_bitmap.c \
	mm/pmm.c \
	mm/page_table.c \
	mm/vmm.c \
	mm/va_range.c \
	mm/heap.c \
	mm/kheap.c \
	lib/text/args.c \
	lib/text/line_editor.c \
	lib/text/line_style.c \
	lib/format.c \
	lib/elf.c \
	lib/fs/ext2.c \
	lib/fs/fat.c \
	lib/fs/path.c \
	lib/net/net.c \
	lib/net/dhcp.c \
	lib/net/dns.c \
	lib/net/http.c \
	lib/net/tcp_congestion.c \
	lib/crypto/crc32.c \
	lib/text/expr.c \
	lib/crypto/accounts.c \
	lib/crypto/sha256.c \
	lib/crypto/chacha20.c \
	lib/crypto/base64.c \
	lib/text/expand.c \
	lib/text/glob.c \
	lib/text/diff.c \
	lib/time/calendar.c \
	lib/art/aurora.c \
	lib/art/pixel_art.c \
	lib/net/weather.c \
	lib/time/timezone.c \
	lib/text/term_input.c \
	lib/text/text_tools.c \
	lib/fs/ramfs.c \
	lib/text/text_editor.c \
	lib/acpi/aml.c \
	lib/acpi/madt.c \
	lib/acpi/dmar.c \
	lib/byte_queue.c \
	lib/string.c

# Assembly sources (NASM syntax). Objects are named <file>.asm.o so that an
# assembly file can never collide with a C file of the same base name.
KERNEL_ASM_SRCS := \
	arch/x86_64/gdt_load.asm \
	arch/x86_64/isr_stubs.asm \
	arch/x86_64/context_switch.asm \
	arch/x86_64/smp_entry.asm \
	kernel/process/programs.asm

KERNEL_OBJS := $(KERNEL_SRCS:%.c=$(OBJ_DIR)/%.o) $(KERNEL_ASM_SRCS:%.asm=$(OBJ_DIR)/%.asm.o)
KERNEL_DEPS := $(KERNEL_OBJS:.o=.d)

# Host-side unit tests: each tests/unit/test_*.c becomes its own executable,
# linked with the kernel sources it tests, listed in UNIT_TEST_LINK_<name>.
UNIT_TEST_SRCS := $(wildcard tests/unit/test_*.c)
UNIT_TEST_BINS := $(UNIT_TEST_SRCS:tests/unit/%.c=$(BUILD_DIR)/unit/%)
HOST_OBJ_DIR   := $(BUILD_DIR)/host-obj

UNIT_TEST_LINK_test_format := lib/format.c
UNIT_TEST_LINK_test_cmdline := kernel/cmdline.c
UNIT_TEST_LINK_test_page_bitmap := mm/page_bitmap.c
UNIT_TEST_LINK_test_paging :=
UNIT_TEST_LINK_test_page_table := mm/page_table.c
UNIT_TEST_LINK_test_va_range := mm/va_range.c
UNIT_TEST_LINK_test_heap := mm/heap.c
UNIT_TEST_LINK_test_pit_divisor :=
UNIT_TEST_LINK_test_scancode := drivers/input/scancode.c
UNIT_TEST_LINK_test_ring_buffer :=
UNIT_TEST_LINK_test_wait_list :=
UNIT_TEST_LINK_test_block := kernel/fs/block.c
UNIT_TEST_LINK_test_mount := kernel/fs/mount.c lib/fs/path.c
UNIT_TEST_LINK_test_outline := lib/font/font.c lib/font/fonts.c
UNIT_TEST_LINK_test_aurora := lib/art/aurora.c lib/art/pixel_art.c
UNIT_TEST_LINK_test_decimal := lib/number/decimal.c
UNIT_TEST_LINK_test_sheet := lib/office/sheet.c lib/number/decimal.c
UNIT_TEST_LINK_test_chart := lib/office/chart.c lib/office/sheet.c lib/number/decimal.c
UNIT_TEST_LINK_test_rich := lib/office/rich.c
UNIT_TEST_LINK_test_args := lib/text/args.c
UNIT_TEST_LINK_test_font := drivers/video/font.c
UNIT_TEST_LINK_test_text_grid := drivers/video/text_grid.c
UNIT_TEST_LINK_test_line_editor := lib/text/line_editor.c
UNIT_TEST_LINK_test_hid := drivers/usb/hid.c drivers/input/scancode.c
UNIT_TEST_LINK_test_dmar := lib/acpi/dmar.c
UNIT_TEST_LINK_test_pci := drivers/pci/pci_class.c
UNIT_TEST_LINK_test_line_style := lib/text/line_style.c
UNIT_TEST_LINK_test_rtc := drivers/rtc/rtc_decode.c
UNIT_TEST_LINK_test_cpuid := arch/x86_64/cpuid_decode.c
UNIT_TEST_LINK_test_ramfs := lib/fs/ramfs.c
UNIT_TEST_LINK_test_text_editor := lib/text/text_editor.c
UNIT_TEST_LINK_test_elf := lib/elf.c
UNIT_TEST_LINK_test_fat := lib/fs/fat.c
UNIT_TEST_LINK_test_path := lib/fs/path.c
UNIT_TEST_LINK_test_net := lib/net/net.c
UNIT_TEST_LINK_test_dhcp := lib/net/dhcp.c
UNIT_TEST_LINK_test_dns := lib/net/dns.c
UNIT_TEST_LINK_test_http := lib/net/http.c
UNIT_TEST_LINK_test_tcp_congestion := lib/net/tcp_congestion.c
UNIT_TEST_LINK_test_tcp := lib/net/net.c lib/net/tcp_congestion.c
UNIT_TEST_LINK_test_crc32 := lib/crypto/crc32.c
UNIT_TEST_LINK_test_expr := lib/text/expr.c
UNIT_TEST_LINK_test_sha256 := lib/crypto/sha256.c
UNIT_TEST_LINK_test_accounts := lib/crypto/accounts.c lib/format.c
UNIT_TEST_LINK_test_chacha20 := lib/crypto/chacha20.c
UNIT_TEST_LINK_test_base64 := lib/crypto/base64.c
UNIT_TEST_LINK_test_expand := lib/text/expand.c
UNIT_TEST_LINK_test_glob := lib/text/glob.c
UNIT_TEST_LINK_test_diff := lib/text/diff.c lib/text/text_tools.c
UNIT_TEST_LINK_test_calendar := lib/time/calendar.c
UNIT_TEST_LINK_test_weather := lib/net/weather.c
UNIT_TEST_LINK_test_timezone := lib/time/timezone.c lib/time/calendar.c
UNIT_TEST_LINK_test_term_input := lib/text/term_input.c
UNIT_TEST_LINK_test_text_tools := lib/text/text_tools.c
UNIT_TEST_LINK_test_aml := lib/acpi/aml.c
UNIT_TEST_LINK_test_madt := lib/acpi/madt.c
UNIT_TEST_LINK_test_byte_queue := lib/byte_queue.c
UNIT_TEST_LINK_test_spinlock :=
UNIT_TEST_LINK_test_ext2 := lib/fs/ext2.c

# Host object paths for a list of C sources.
host_objs = $(patsubst %.c,$(HOST_OBJ_DIR)/%.o,$(1))

FORMAT_FILES := $(KERNEL_SRCS) \
	$(shell find kernel arch drivers lib mm tests/unit tools -name '*.h' 2>/dev/null) \
	$(UNIT_TEST_SRCS) $(wildcard tools/*.c)

# ---------------------------------------------------------------------------
# Flags
# ---------------------------------------------------------------------------
# Warnings: errors for all project-owned code.
WARNINGS := \
	-Wall -Wextra -Werror \
	-Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wmissing-declarations \
	-Wpointer-arith -Wcast-align -Wwrite-strings -Wundef -Wvla \
	-Wimplicit-fallthrough

# Freestanding kernel code generation for x86_64:
#   -ffreestanding / -fno-builtin  no hosted C library; don't assume libc semantics
#   -fstack-protector-strong       canary in every frame with an array or a
#   -mstack-protector-guard=global local whose address is taken; the guard is
#                                  one global (no TLS), see kernel/panic.c
#   -fno-PIC                       absolute addressing; kernel is not relocatable
#   -mcmodel=kernel                code lives in the top 2 GiB (see linker script)
#   -mno-red-zone                  interrupts would clobber the 128-byte red zone
#   -mno-80387/-mno-mmx/-mno-sse*  the FPU/SIMD registers are programs': saved at
#                                  each thread switch, not on interrupts, so the
#                                  kernel must not touch them
#   -fno-omit-frame-pointer        keeps stack traces possible for panics later
KERNEL_CFLAGS := \
	--target=$(TARGET_TRIPLE) \
	-std=c17 -O2 -g -pipe \
	$(WARNINGS) \
	-ffreestanding -fno-builtin \
	-fstack-protector-strong -mstack-protector-guard=global -fno-stack-check \
	-fno-PIC -fno-pie \
	-fno-common -fno-strict-aliasing \
	-fno-asynchronous-unwind-tables -fno-unwind-tables \
	-fno-omit-frame-pointer \
	-ffunction-sections -fdata-sections \
	-m64 -march=x86-64 \
	-mno-80387 -mno-mmx -mno-sse -mno-sse2 \
	-mno-red-zone -mcmodel=kernel

# -isystem: warnings inside the third-party Limine header are not ours to fix.
KERNEL_CPPFLAGS := \
	-I. \
	-isystem $(DEPS_DIR)/limine-protocol/include \
	-MMD -MP

# NASM: 64-bit ELF objects with DWARF debug info (for GDB), all warnings
# enabled and treated as errors, and dependency files like the C rule.
KERNEL_NASMFLAGS := \
	-f elf64 \
	-g -F dwarf \
	-w+all -Werror

KERNEL_LDFLAGS := \
	-m elf_x86_64 \
	-nostdlib -static \
	-z max-page-size=0x1000 \
	-z noexecstack \
	--gc-sections \
	--build-id=sha1 \
	-T $(LINKER_SCRIPT)

# Unit tests run on the build machine, so they use the host compiler with a
# hosted C library, plus sanitizers to catch undefined behaviour and memory
# errors in the code under test.
HOST_TEST_CFLAGS := \
	-std=c17 -O1 -g \
	$(WARNINGS) \
	-fsanitize=address,undefined -fno-sanitize-recover=all \
	-I. -Itests/unit

# The disk `make run` attaches: made empty once, then kept between runs, so
# what is saved on it stays. Delete it for a fresh one.
RUN_DISK := $(BUILD_DIR)/disk.img

QEMU_FLAGS := \
	-machine q35 \
	-m 256M \
	-drive if=pflash,format=raw,readonly=on,file=$(OVMF_CODE) \
	-drive if=pflash,format=raw,file=$(OVMF_VARS_COPY) \
	-cdrom $(ISO_IMAGE) \
	-drive if=none,format=raw,id=disk0,file=$(RUN_DISK) \
	-device ide-hd,drive=disk0,bus=ide.0

$(RUN_DISK):
	@mkdir -p $(dir $@)
	truncate -s 64M $@

# ---------------------------------------------------------------------------
# Targets
# ---------------------------------------------------------------------------
TEST_PARTS := $(addprefix test-part-,shell disk programs desktop)
.PHONY: $(TEST_PARTS) all kernel iso windows-zip deps run run-gui debug tools test test-desk test-apps test-office test-virtio test-diskerror test-nvme test-iommu test-usb test-nmi test-users test-users-refused test-ext2 test-install test-power test-fallback test-smp test-smp2 test-smp8 test-smp16 test-smp-long test-faults test-fat unit-test check-format format clean distclean help

all: iso

kernel: $(KERNEL_ELF)

iso: $(ISO_IMAGE)

deps: $(DEPS_STAMP)

$(DEPS_STAMP): tools/fetch-deps.sh
	./tools/fetch-deps.sh $(DEPS_DIR)
	touch $@

# Objects need limine.h, which only exists after the fetch (order-only prereq).
$(OBJ_DIR)/%.o: %.c | $(DEPS_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(KERNEL_CFLAGS) $(KERNEL_CPPFLAGS) -c $< -o $@

$(OBJ_DIR)/%.asm.o: %.asm
	@mkdir -p $(dir $@)
	$(NASM) $(KERNEL_NASMFLAGS) -i$(BUILD_DIR)/ -MD $(@:.o=.d) -MP $< -o $@

# User programs (user/*/*.c): static ELF executables for ring 3, built into
# the kernel image by kernel/process/programs.asm. Built without SSE all the same
# (simpler code); a program may use the FPU and SSE registers, which the
# kernel saves at every thread switch (user/tests/fputest.c).
USER_PROGRAMS := sandbox hello fault spin churn tree worm note life starfall spawn copy env \
                 sh init echo cat ls cp mv rm mkdir grep wc ps top memtest fetch \
                 filetest fputest waitbench chmod whoami fuzz httpd udp ping nc desk paint \
                 files notepad calculator tasks settings calendar sheets writer slides
USER_DIR      := $(BUILD_DIR)/user
USER_ELFS     := $(USER_PROGRAMS:%=$(USER_DIR)/%.elf)
USER_CFLAGS   := --target=x86_64-unknown-none-elf -std=c17 -O2 -g -ffreestanding -fno-builtin \
	-nostdlib -fpie -fvisibility=hidden -fno-stack-protector -mno-80387 -mno-mmx -mno-sse -mno-sse2 \
	-Wall -Wextra -Werror -Iuser/lib

# A program's folder is only for the reader: its name alone says what is built.
vpath %.c user/lib user/system user/utils user/net user/games user/tests user/apps

$(USER_DIR)/%.o: %.c Makefile user/lib/aureon.h
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -c $< -o $@

$(USER_DIR)/mv.o: user/utils/cp.c

# The shell takes lines as long as those of its files.
$(USER_DIR)/sh.o $(USER_DIR)/lib/text/line_editor.o: USER_CFLAGS += -I. -DLINE_EDITOR_MAX=255
$(USER_DIR)/sh.o: lib/text/line_editor.h lib/text/glob.h
$(USER_DIR)/sh.elf: $(USER_DIR)/lib/text/line_editor.o $(USER_DIR)/lib/text/glob.o

# Parsers shared with the kernel.
$(USER_DIR)/lib/%.o: lib/%.c lib/%.h Makefile
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -I. -c $< -o $@

$(USER_DIR)/httpd.o: USER_CFLAGS += -I.
$(USER_DIR)/httpd.o: lib/net/http.h lib/fs/path.h
$(USER_DIR)/httpd.elf: $(USER_DIR)/lib/net/http.o $(USER_DIR)/lib/fs/path.o

# For a program that draws: text and shapes.
CANVAS_OBJS := $(USER_DIR)/canvas.o $(USER_DIR)/lib/font/font.o $(USER_DIR)/lib/font/fonts.o \
               $(USER_DIR)/pixel_font.o $(USER_DIR)/lib/art/aurora.o $(USER_DIR)/lib/art/pixel_art.o
DRAWING_OBJS := $(USER_DIR)/canvas.o $(USER_DIR)/icons.o
# The letters of the console and the old desktop.
$(USER_DIR)/pixel_font.o: drivers/video/font.c drivers/video/font.h Makefile
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -I. -c $< -o $@
$(DRAWING_OBJS): USER_CFLAGS += -I.
$(DRAWING_OBJS): user/lib/canvas.h user/lib/icons.h lib/font/font.h lib/art/pixel_art.h drivers/video/font.h
$(USER_DIR)/lib/font/fonts.o: lib/font/fonts.c lib/font/font.h Makefile
	@mkdir -p $(dir $@)
	$(CC) $(USER_CFLAGS) -I. -c $< -o $@

$(USER_DIR)/desk.o: USER_CFLAGS += -I.
$(USER_DIR)/paint.o $(USER_DIR)/sh.o $(USER_DIR)/fault.o: user/lib/window.h
$(USER_DIR)/desk.o: user/lib/window.h user/lib/icons.h user/lib/canvas.h lib/font/font.h lib/art/aurora.h lib/text/key_codes.h lib/fs/path.h lib/time/calendar.h lib/net/weather.h
$(USER_DIR)/desk.elf: $(CANVAS_OBJS) $(USER_DIR)/icons.o $(USER_DIR)/lib/fs/path.o $(USER_DIR)/lib/time/calendar.o $(USER_DIR)/lib/net/weather.o

# The applications: a window, and what each works with.
RICH_ELFS := $(USER_DIR)/writer.elf $(USER_DIR)/slides.elf
DOCUMENT_ELFS := $(USER_DIR)/notepad.elf $(USER_DIR)/sheets.elf $(RICH_ELFS)
APP_ELFS := $(USER_DIR)/files.elf $(USER_DIR)/calculator.elf \
            $(USER_DIR)/tasks.elf $(USER_DIR)/settings.elf $(USER_DIR)/calendar.elf \
            $(DOCUMENT_ELFS)
$(USER_DIR)/app.o $(USER_DIR)/document.o $(APP_ELFS:.elf=.o): USER_CFLAGS += -I.
$(USER_DIR)/app.o $(USER_DIR)/document.o $(APP_ELFS:.elf=.o): user/lib/app.h user/lib/window.h user/lib/canvas.h \
	user/lib/icons.h lib/font/font.h lib/art/aurora.h lib/text/key_codes.h
$(APP_ELFS): $(USER_DIR)/app.o $(USER_DIR)/icons.o $(CANVAS_OBJS)
$(DOCUMENT_ELFS:.elf=.o): user/lib/document.h
$(DOCUMENT_ELFS): $(USER_DIR)/document.o
$(USER_DIR)/files.elf $(DOCUMENT_ELFS): $(USER_DIR)/lib/fs/path.o
$(USER_DIR)/chart_view.o: USER_CFLAGS += -I.
$(USER_DIR)/chart_view.o: user/lib/chart_view.h user/lib/app.h user/lib/window.h user/lib/canvas.h user/lib/icons.h lib/font/font.h
$(USER_DIR)/chart_view.o $(USER_DIR)/lib/office/chart.o $(USER_DIR)/sheets.o: lib/office/chart.h lib/office/sheet.h lib/number/decimal.h
$(USER_DIR)/sheets.o: user/lib/chart_view.h
$(USER_DIR)/sheets.elf: $(USER_DIR)/chart_view.o $(USER_DIR)/lib/office/chart.o $(USER_DIR)/lib/office/sheet.o $(USER_DIR)/lib/number/decimal.o
$(USER_DIR)/rich_view.o: USER_CFLAGS += -I.
$(USER_DIR)/rich_view.o $(RICH_ELFS:.elf=.o): user/lib/rich_view.h user/lib/app.h user/lib/window.h \
	user/lib/canvas.h user/lib/icons.h lib/font/font.h lib/office/rich.h lib/text/key_codes.h
$(RICH_ELFS): $(USER_DIR)/rich_view.o $(USER_DIR)/lib/office/rich.o
$(USER_DIR)/notepad.elf: $(USER_DIR)/lib/text/text_editor.o
$(USER_DIR)/calculator.elf: $(USER_DIR)/lib/number/decimal.o
$(USER_DIR)/calendar.elf: $(USER_DIR)/lib/time/calendar.o

$(USER_DIR)/%.elf: $(USER_DIR)/%.o $(USER_DIR)/crt0.o user/lib/user.ld Makefile
	$(LD) -m elf_x86_64 -nostdlib -static -pie --no-dynamic-linker \
		-z max-page-size=0x1000 -z noexecstack -z norelro --strip-all -T user/lib/user.ld $(filter %.o,$^) -o $@

$(OBJ_DIR)/kernel/process/programs.asm.o: $(USER_ELFS)

$(KERNEL_ELF): $(KERNEL_OBJS) $(LINKER_SCRIPT)
	@mkdir -p $(dir $@)
	$(LD) $(KERNEL_LDFLAGS) $(KERNEL_OBJS) -o $@

# Recipe for a UEFI-only El Torito image. Limine's UEFI loader is placed both
# as the default removable-media path (EFI/BOOT/BOOTX64.EFI) and inside the
# EFI system partition image (limine-uefi-cd.bin) that xorriso embeds.
#   $(1)  staging directory (deleted afterwards)
#   $(2)  output ISO
#   $(3)  kernel command line, or empty for none. Appended as a cmdline:
#         option to the boot entry, which is the last entry in limine.conf.
define build_iso
	rm -rf $(1)
	mkdir -p $(1)/boot/limine $(1)/EFI/BOOT
	cp $(KERNEL_ELF) $(1)/boot/aureon-kernel.elf
	cp $(LIMINE_CONF) $(DEPS_DIR)/limine/limine-uefi-cd.bin $(1)/boot/limine/
	$(if $(3),printf '    cmdline: %s\n' '$(3)' >> $(1)/boot/limine/limine.conf)
	cp $(DEPS_DIR)/limine/BOOTX64.EFI $(1)/EFI/BOOT/
	$(XORRISO) -as mkisofs -R -r -J \
		-hfsplus -apm-block-size 2048 \
		--efi-boot boot/limine/limine-uefi-cd.bin \
		-efi-boot-part --efi-boot-image --protective-msdos-label \
		$(1) -o $(2)
	rm -rf $(1)
endef

$(ISO_IMAGE): $(KERNEL_ELF) $(LIMINE_CONF) $(DEPS_STAMP)
	$(call build_iso,$(ISO_ROOT),$@,)

# The same kernel on the PICs and the PIT (see test-fallback).
FALLBACK_ISO := $(BUILD_DIR)/fallback.iso

$(FALLBACK_ISO): $(KERNEL_ELF) $(LIMINE_CONF) $(DEPS_STAMP)
	$(call build_iso,$(BUILD_DIR)/fallback-root,$@,ioapic=off lapictimer=off dhcplease=4)

# Fault-injection images: the same kernel, booted with selftest=<case> (see
# kernel/selftest.h). One image per case.
SELFTEST_CASES := fault-de fault-ud fault-gp fault-pf fault-df pmm-double-free \
	vmm-write-text vmm-exec-data kernel-stack-overflow ist-stack-overflow \
	vmm-alloc-guard vmm-bad-free heap-double-free heap-bad-free heap-overflow \
	irq-unhandled fb-fault mutex-not-owner lock-twice lock-deadlock smep smap stack-smash
SELFTEST_ISOS  := $(SELFTEST_CASES:%=$(SELFTEST_DIR)/%.iso)

$(SELFTEST_DIR)/%.iso: $(KERNEL_ELF) $(LIMINE_CONF) $(DEPS_STAMP)
	@mkdir -p $(dir $@)
	$(call build_iso,$(SELFTEST_DIR)/$*-root,$@,selftest=$*)

$(OVMF_VARS_COPY): $(OVMF_VARS)
	@mkdir -p $(dir $@)
	cp $< $@

# Headless: serial console on this terminal. Quit QEMU with Ctrl-A then X.
run: $(ISO_IMAGE) $(OVMF_VARS_COPY) $(RUN_DISK)
	$(QEMU) $(QEMU_FLAGS) -no-reboot -display none -serial mon:stdio

# With a display window (framebuffer), serial still on this terminal, and
# the PC speaker played through PulseAudio (WSLg and most Linux desktops
# have it); `make run-gui AUDIO=` for none.
AUDIO ?= -audiodev pa,id=sound0 -machine pcspk-audiodev=sound0
run-gui: $(ISO_IMAGE) $(OVMF_VARS_COPY) $(RUN_DISK)
	$(QEMU) $(QEMU_FLAGS) $(AUDIO) -serial mon:stdio

# Freeze at startup and wait for GDB on localhost:1234. See docs/BUILDING.md.
debug: $(ISO_IMAGE) $(OVMF_VARS_COPY) $(RUN_DISK)
	$(QEMU) $(QEMU_FLAGS) -no-reboot -display none -serial mon:stdio -s -S

# What people on Windows download: the ISO, a launcher, and the licenses.
windows-zip: $(ISO_IMAGE)
	rm -rf $(BUILD_DIR)/windows $(BUILD_DIR)/aureon-os-windows.zip
	mkdir -p $(BUILD_DIR)/windows
	cp $(ISO_IMAGE) tools/windows/run-aureon-os.cmd $(BUILD_DIR)/windows/
	cp LICENSE $(BUILD_DIR)/windows/LICENSE.txt
	cp $(DEPS_DIR)/limine/LICENSE $(BUILD_DIR)/windows/LICENSE-Limine.txt
	cd $(BUILD_DIR)/windows && $(PYTHON) -m zipfile -c ../aureon-os-windows.zip *

# The tests start from the system variable store; boot_test.py gives each boot
# its own copy, so one interrupted run cannot leave a corrupt store behind.
BOOT_TEST := $(PYTHON) tests/integration/boot_test.py \
	--qemu $(QEMU) --ovmf-code $(OVMF_CODE) --ovmf-vars $(OVMF_VARS)

# The boot test, in parts that run at the same time, each on a machine with a
# fresh, empty 64 MiB disk. `make test-part-disk` runs one of them alone.
# The empty disk `make test` attaches, in the system's temporary directory:
# a build directory on a slow filesystem (such as a Windows drive under
# WSL) makes every disk request slow.
TEST_DISK ?= $(or $(TMPDIR),/tmp)/aureon-test-disk-$(shell id -u).img

test: $(ISO_IMAGE)
	$(MAKE) --jobs=4 --output-sync=target --keep-going $(TEST_PARTS)

$(TEST_PARTS): test-part-%: $(ISO_IMAGE)
	rm -f $(TEST_DISK).$*
	truncate -s 64M $(TEST_DISK).$*
	$(BOOT_TEST) --case $* --timeout 600 --iso $(ISO_IMAGE) --disk $(TEST_DISK).$*

# Windows in user space: desk, and programs that draw in it.
test-desk: $(ISO_IMAGE)
	$(BOOT_TEST) --case desk --iso $(ISO_IMAGE)

# desk's applications: files, notepad, calculator, tasks and settings.
test-apps: $(ISO_IMAGE)
	$(BOOT_TEST) --case apps --iso $(ISO_IMAGE)

# desk's Writer and Slides.
test-office: $(ISO_IMAGE)
	$(BOOT_TEST) --case office --iso $(ISO_IMAGE)

# The network on a virtio-net card in place of the e1000e.
test-virtio: $(ISO_IMAGE)
	rm -f $(TEST_DISK)
	truncate -s 64M $(TEST_DISK)
	$(BOOT_TEST) --case virtio --iso $(ISO_IMAGE) --disk $(TEST_DISK)

# A disk that fails a read, a write and a flush, once each.
test-diskerror: $(ISO_IMAGE)
	rm -f $(TEST_DISK).err
	truncate -s 64M $(TEST_DISK).err
	$(BOOT_TEST) --case diskerror --iso $(ISO_IMAGE) \
		--disk blkdebug:tests/integration/disk_errors.conf:$(TEST_DISK).err

# The disk on an NVMe controller in place of the AHCI one.
test-nvme: $(ISO_IMAGE)
	rm -f $(TEST_DISK).nvme
	truncate -s 64M $(TEST_DISK).nvme
	$(BOOT_TEST) --case nvme --iso $(ISO_IMAGE) --disk $(TEST_DISK).nvme

# Every device behind an Intel IOMMU, with a SATA and with an NVMe disk.
test-iommu: $(ISO_IMAGE)
	rm -f $(TEST_DISK).iommu $(TEST_DISK).iommu2
	truncate -s 64M $(TEST_DISK).iommu $(TEST_DISK).iommu2
	$(BOOT_TEST) --case iommu --iso $(ISO_IMAGE) --disk $(TEST_DISK).iommu
	$(BOOT_TEST) --case iommu-nvme --iso $(ISO_IMAGE) --disk $(TEST_DISK).iommu2

# A keyboard and a mouse on USB only: no PS/2 controller.
test-usb: $(ISO_IMAGE)
	$(BOOT_TEST) --case usb --iso $(ISO_IMAGE)

# A hardware failure (NMI) while a program runs.
test-nmi: $(ISO_IMAGE)
	$(BOOT_TEST) --case nmi --iso $(ISO_IMAGE)

# User accounts on a blank disk, then the login that disk brings.
test-users: $(ISO_IMAGE)
	rm -f $(TEST_DISK).users
	truncate -s 64M $(TEST_DISK).users
	$(BOOT_TEST) --case users --iso $(ISO_IMAGE) --disk $(TEST_DISK).users
	$(BOOT_TEST) --case users-again --iso $(ISO_IMAGE) --disk $(TEST_DISK).users

# What a user may not do.
test-users-refused: $(ISO_IMAGE)
	rm -f $(TEST_DISK).refused
	truncate -s 64M $(TEST_DISK).refused
	$(BOOT_TEST) --case users-refused --iso $(ISO_IMAGE) --disk $(TEST_DISK).refused

# An ext2 disk (needs e2fsprogs): e2fsck must find nothing to say about what
# was written, then it is marked as if a change had been cut short.
test-ext2: $(ISO_IMAGE)
	rm -rf $(TEST_DISK).ext2 $(BUILD_DIR)/ext2-tree
	mkdir -p $(BUILD_DIR)/ext2-tree
	echo "hello ext2" > $(BUILD_DIR)/ext2-tree/hello.txt
	touch $(BUILD_DIR)/ext2-tree/$$(printf 'z%.0s' $$(seq 200)) # longer than ls had room for
	mke2fs -q -t ext2 -E root_owner=0:0 -L AUREON-EXT2 -d $(BUILD_DIR)/ext2-tree $(TEST_DISK).ext2 64M
	debugfs -w -R "sif /hello.txt uid 0" $(TEST_DISK).ext2 # whoever builds this
	$(BOOT_TEST) --case ext2 --iso $(ISO_IMAGE) --disk $(TEST_DISK).ext2
	e2fsck -fn $(TEST_DISK).ext2
	debugfs -R "dump /d/sh $(BUILD_DIR)/ext2-tree/sh" $(TEST_DISK).ext2
	cmp $(USER_DIR)/sh.elf $(BUILD_DIR)/ext2-tree/sh
	debugfs -w -R "ssv state 0" $(TEST_DISK).ext2
	$(BOOT_TEST) --case ext2-marked --iso $(ISO_IMAGE) --disk $(TEST_DISK).ext2

# Install on a blank disk from the ISO, then boot that disk alone.
test-install: $(ISO_IMAGE)
	rm -f $(TEST_DISK)
	truncate -s 64M $(TEST_DISK)
	$(BOOT_TEST) --case install --iso $(ISO_IMAGE) --disk $(TEST_DISK)
	$(BOOT_TEST) --case installed --iso $(ISO_IMAGE) --disk $(TEST_DISK)

# Boot every fault-injection image. All cases run even if one fails; the
# target fails if any did.
# Boot normally, type shutdown or reboot, and expect QEMU to exit.

test-power: $(ISO_IMAGE)
	$(BOOT_TEST) --case shutdown --iso $(ISO_IMAGE)
	$(BOOT_TEST) --case reboot --iso $(ISO_IMAGE)

# Boot with ioapic=off lapictimer=off: type, sleep, read the uptime, power off.
test-fallback: $(FALLBACK_ISO)
	$(BOOT_TEST) --case fallback --iso $(FALLBACK_ISO)

test-smp: $(ISO_IMAGE)
	$(BOOT_TEST) --case smp --iso $(ISO_IMAGE)

test-smp2: $(ISO_IMAGE)
	AUREON_SMP_CPUS=2 $(BOOT_TEST) --case smp --iso $(ISO_IMAGE)

test-smp8: $(ISO_IMAGE)
	AUREON_SMP_CPUS=8 $(BOOT_TEST) --case smp --iso $(ISO_IMAGE)

# Sixteen CPUs, the most the kernel takes (SMP_CPU_MAX). Slow under TCG,
# so not in CI.
test-smp16: $(ISO_IMAGE)
	AUREON_SMP_CPUS=16 $(BOOT_TEST) --case smp --iso $(ISO_IMAGE)

# The SMP session on 2, 4 and 8 CPUs with a longer randomized stress:
# make test-smp-long SEED=7 ROUNDS=3000. The same seed gives each worker
# the same actions; the interleaving on the CPUs still varies.
SEED   ?= 1
ROUNDS ?= 2000
STRESS_ISO := $(BUILD_DIR)/stress.iso

.PHONY: $(STRESS_ISO)
$(STRESS_ISO): $(KERNEL_ELF) $(LIMINE_CONF) $(DEPS_STAMP)
	$(call build_iso,$(BUILD_DIR)/stress-root,$@,smpstress=$(SEED):$(ROUNDS))

test-smp-long: $(STRESS_ISO)
	@for cpus in 2 4 8; do \
		AUREON_SMP_CPUS=$$cpus AUREON_CMDLINE=smpstress=$(SEED):$(ROUNDS) \
			$(BOOT_TEST) --case smp --iso $(STRESS_ISO) || exit 1; \
	done

test-faults: $(SELFTEST_ISOS)
	@failed=""; \
	for case in $(SELFTEST_CASES); do \
		$(BOOT_TEST) --case $$case --iso $(SELFTEST_DIR)/$$case.iso || failed="$$failed $$case"; \
	done; \
	if [ -n "$$failed" ]; then echo "test-faults: FAILED:$$failed"; exit 1; fi; \
	echo "test-faults: all $(words $(SELFTEST_CASES)) cases passed"

# Host objects are only reached through the pattern rule below, so make would
# treat them as intermediate files and delete them after each run, forcing a
# full rebuild every time. .PRECIOUS keeps them.
.PRECIOUS: $(HOST_OBJ_DIR)/%.o

$(HOST_OBJ_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_TEST_CFLAGS) -MMD -MP -c $< -o $@

# Second expansion lets each test's prerequisites depend on its own name ($*).
.SECONDEXPANSION:
$(BUILD_DIR)/unit/%: $(HOST_OBJ_DIR)/tests/unit/%.o $$(call host_objs,$$(UNIT_TEST_LINK_$$*))
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_TEST_CFLAGS) $^ -o $@

# test_ext2 reads images mke2fs makes (e2fsprogs).
$(BUILD_DIR)/unit/test_ext2: | $(BUILD_DIR)/unit/ext2-1k.img
$(BUILD_DIR)/unit/ext2-1k.img: tests/unit/make_ext2_images.sh
	sh $< $(BUILD_DIR)/unit

unit-test: $(UNIT_TEST_BINS)
	@set -e; for test in $(UNIT_TEST_BINS); do ./$$test; done

# Host tools: mkfs-aureon and fsck-aureon, on disk image files.
HOST_TOOLS := $(BUILD_DIR)/tools/mkfs-aureon $(BUILD_DIR)/tools/fsck-aureon
tools: $(HOST_TOOLS)

$(BUILD_DIR)/tools/%: $(HOST_OBJ_DIR)/tools/%.o $(HOST_OBJ_DIR)/lib/fs/fat.o
	@mkdir -p $(dir $@)
	$(HOST_CC) $(HOST_TEST_CFLAGS) $^ -o $@

# lib/fs/fat.c against mtools, both ways (needs mtools).
test-fat: $(BUILD_DIR)/unit/test_fat $(HOST_TOOLS)
	./tools/fat-interop.sh

check-format:
	$(CLANG_FORMAT) --dry-run --Werror $(FORMAT_FILES)

format:
	$(CLANG_FORMAT) -i $(FORMAT_FILES)

clean:
	rm -rf $(BUILD_DIR)

distclean: clean
	rm -rf $(DEPS_DIR)

help:
	@echo "AUREON OS build targets:"
	@echo "  all (default)  build the bootable ISO ($(ISO_IMAGE))"
	@echo "  kernel         build only the kernel ELF ($(KERNEL_ELF))"
	@echo "  deps           fetch pinned Limine dependencies into $(DEPS_DIR)/"
	@echo "  run            boot in QEMU, headless, serial on this terminal"
	@echo "  run-gui        boot in QEMU with a display window"
	@echo "  debug          boot in QEMU halted, waiting for GDB on :1234"
	@echo "  test           boot in QEMU and verify the expected serial output"
	@echo "  test-fallback  boot on the PICs and the PIT (ioapic=off lapictimer=off)"
	@echo "  test-smp       boot on four CPUs: start-up, stress, TLB shootdown"
	@echo "  test-smp2      the same on two CPUs"
	@echo "  test-smp8      the same on eight CPUs"
	@echo "  test-smp16     the same on sixteen CPUs (slow; not in CI)"
	@echo "  test-smp-long  2, 4 and 8 CPUs with a long seeded stress (SEED=, ROUNDS=)"
	@echo "  test-faults    boot with each deliberate CPU fault; verify the reports"
	@echo "  unit-test      build and run host-side unit tests"
	@echo "  check-format   verify clang-format compliance"
	@echo "  format         apply clang-format in place"
	@echo "  clean          remove $(BUILD_DIR)/"
	@echo "  distclean      also remove downloaded dependencies"

-include $(KERNEL_DEPS) $(shell find $(HOST_OBJ_DIR) -name '*.d' 2>/dev/null)
