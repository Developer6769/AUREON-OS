# Building AUREON OS

The workflow below has been verified end-to-end (build, QEMU boot,
`make test`) with:

| Component | Version |
|-----------|---------|
| Host | Windows 11 + WSL2, Ubuntu 24.04 |
| Clang / LLD | 18.1.3 |
| GNU Make | 4.3 |
| xorriso | 1.5.6 |
| QEMU | 8.2.2 (Ubuntu package 1:8.2.2+ds-0ubuntu1.20) |
| OVMF | edk2 2024.02 (Ubuntu package 2024.02-2ubuntu0.10) |

## Host requirements

AUREON OS builds on Linux. On Windows, use **WSL2 with Ubuntu 24.04**; the
same environment is used by CI, so local and CI builds behave identically.

```bash
sudo apt update
sudo apt install -y build-essential clang lld nasm xorriso mtools \
    e2fsprogs \
    qemu-system-x86 ovmf gdb git python3 clang-format clang-tools
```

| Tool | Purpose |
|------|---------|
| `clang` | C compiler, used as a cross-compiler via `--target=x86_64-unknown-none-elf` |
| `ld.lld` (from `lld`) | Linker for the freestanding kernel ELF |
| `make` (from `build-essential`) | Build orchestration (GNU Make 4.x) |
| `xorriso` | Assembles the bootable ISO image |
| `qemu-system-x86_64` | Virtual machine for running and testing |
| `ovmf` | UEFI firmware for QEMU (`/usr/share/OVMF/OVMF_CODE_4M.fd`) |
| `gdb` | Kernel debugging over QEMU's GDB stub |
| `python3` | Test automation |
| `clang-format` | Formatting checks |
| `git` | Fetching pinned dependencies |

`nasm` and `mtools` are not needed yet; they are listed so the environment
is ready for later milestones (assembly stubs, FAT disk images).

### Why Clang instead of a custom `x86_64-elf-gcc`?

A GCC cross-compiler must be built from source for each target, which takes
time and is easy to get subtly wrong. Clang includes every backend and
switches target with a flag, and `ld.lld` understands the same linker
scripts. A GCC cross-compiler will be added later as a second compiler for
additional validation.

### Native Windows toolchains are not supported

Building with MSYS2 directly on Windows is not supported. On Windows 11
machines with **Smart App Control** enabled, MSYS2's unsigned `clang`,
`ld.lld` and `qemu-system-x86_64` binaries are blocked from running
(error `0xC0E90002`, a code-integrity policy violation). WSL2 is not
affected, because its tools are Linux binaries running inside a VM.

### Clone outside synced folders, without spaces in the path

GNU Make does not handle spaces in paths, and file-sync services (OneDrive,
Dropbox) can lock files mid-build. Use a path such as `C:\dev\aureon-os`
(`/mnt/c/dev/aureon-os` inside WSL) or a directory in the WSL filesystem.

## Third-party dependencies

`make` runs `tools/fetch-deps.sh` on the first build. It downloads pinned
versions into `third_party/` (ignored by git):

| Dependency | Version | Used for |
|------------|---------|----------|
| Limine (binary release) | `v11.2.1-binary` | `BOOTX64.EFI`, `limine-uefi-cd.bin` |
| limine-protocol | commit `877c2d4` | `limine.h`, compiled into the kernel |

## Build targets

| Command | Result |
|---------|--------|
| `make` | Builds `build/aureon-os.iso` |
| `make kernel` | Builds only `build/aureon-kernel.elf` |
| `make run` | Boots in QEMU, headless, serial output in the terminal |
| `make run-gui` | Boots in QEMU with a display window |
| `make debug` | Boots QEMU paused, waiting for GDB on port 1234 |
| `make test` | Boots in QEMU and verifies the serial output |
| `make check-format` | Fails if any source file is not clang-formatted |
| `make format` | Reformats sources in place |
| `make clean` | Removes `build/` |
| `make distclean` | Also removes `third_party/` |

To quit `make run`, press **Ctrl-A**, then **X**.

## Expected serial output

```
AUREON OS 0.1.0-dev
[boot] Limine base revision 6 accepted
[boot] early initialization complete
[shell] AUREON OS shell; type 'help' for commands
```

Firmware and bootloader messages may appear before these lines.

The shell then waits for commands typed on the PS/2 keyboard (see
[SHELL.md](SHELL.md)). To type, use `make run-gui` and type into the
QEMU window; the output appears in the window and in the terminal. With
`make run` there is no window, and what you type in the terminal goes to the
serial port, which the kernel does not read.

## Debugging with GDB

In one terminal:

```bash
make debug
```

In another:

```bash
gdb build/aureon-kernel.elf \
    -ex 'target remote localhost:1234' \
    -ex 'hbreak kmain' \
    -ex 'continue'
```

Use a hardware breakpoint (`hbreak`): the kernel is not in memory yet when
QEMU starts, so a software breakpoint written into memory would be
overwritten when Limine loads the kernel.

## Overriding tool paths

Every tool and firmware path is a Make variable:

```bash
make CC=clang-18 LD=ld.lld-18
make run OVMF_CODE=/path/to/OVMF_CODE.fd OVMF_VARS=/path/to/OVMF_VARS.fd
```
