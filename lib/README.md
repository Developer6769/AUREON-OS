# lib/

Code that touches no hardware and no kernel state, so that it is tested on
the build machine: `lib/<folder>/<name>.c` has `tests/unit/test_<name>.c`. Some
of it is linked into programs too.

| Path | Contents |
|------|----------|
| `string`, `format`, `elf`, `byte_queue`, `ring_buffer.h`, `spinlock.h`, `wait_list.h` | What everything else is built on |
| `fs/` | FAT12/16/32, ext2, the RAM filesystem, paths |
| `net/` | Packets, DHCP, DNS, HTTP, TCP congestion control, the weather service's reply |
| `crypto/` | SHA-256, ChaCha20, CRC-32, Base64, the accounts file and its password hashes |
| `text/` | Line and text editors, terminal input, argument splitting, variables, wildcards, `diff`, `sort` and the like, expressions |
| `font/` | Outlines of three fonts, drawn at any size with smooth edges (`test_outline`). `fonts.c` is made from Selawik and Cascadia Mono by `tools/make_fonts.py`, under the SIL Open Font License (`OFL.txt`) |
| `art/` | The desktops' icons, wallpaper and color themes (`test_aurora`) |
| `number/` | Decimal numbers with 15 digits, without an FPU |
| `time/` | Calendar and time zones |
| `acpi/` | The AML interpreter, and the MADT and DMAR tables |
