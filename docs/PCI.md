# PCI

At boot the kernel scans the PCI bus and lists every device function it
finds. Devices are only found and described: none is configured yet, and no
driver is attached.

| Component | Status |
|-----------|--------|
| Configuration address encoding, class names, descriptions (`drivers/pci/pci_config.h`, `pci_class.c`) | **Implemented and unit-tested** |
| Bus scan (`drivers/pci/pci.c`), boot log, `pci` command | **Implemented and verified in QEMU** |
| BARs, read by the drivers that use them (e1000 BAR 0, AHCI BAR 5), and the drivers (`drivers/net/`, `drivers/storage/`) | **Implemented** (see NETWORKING.md) |
| Memory-mapped configuration (ECAM), PCI interrupt lines, MSI | Planned |

## Configuration space

Every PCI function has 256 bytes of configuration registers. The legacy
access method, which every PC chipset still supports, takes two I/O ports:

1. Write an address to port `0xcf8`: bit 31 set, then the bus (bits
   23-16), device (15-11), function (10-8) and register offset (7-2).
2. Read the 32-bit register from port `0xcfc`.

`pci_config_address()` builds the address. The scan reads three registers:

| Offset | Contents |
|--------|----------|
| `0x00` | Vendor ID (low 16 bits) and device ID |
| `0x08` | Revision, programming interface, subclass, class (high byte) |
| `0x0c` | Header type in bits 23-16; bit 7 means the device has functions 1-7 |

## The scan

`pci_scan()` checks every bus (256) and device (32) at function 0. A read
from a function that is not there returns all ones, so a vendor ID of
`0xffff` means nothing is there. Functions 1-7 are probed only when
function 0's header has the multifunction bit. That is at least 8192
configuration reads, which take no noticeable time at boot. Up to 64
functions are kept; any more are counted.

A brute-force scan finds devices behind PCI-to-PCI bridges too, since it
reads every bus number, at the cost of probing buses that do not exist.

## Output

Boot lists each function as `bus:device.function vendor:device class`. On
QEMU's q35 machine:

```
[pci] 6 functions found
[pci]   00:00.0 8086:29c0 host bridge
[pci]   00:01.0 1234:1111 VGA controller
[pci]   00:02.0 8086:10d3 Ethernet controller
[pci]   00:1f.0 8086:2918 ISA bridge
[pci]   00:1f.2 8086:2922 SATA controller
[pci]   00:1f.3 8086:2930 SMBus controller
```

The host bridge, ISA (LPC) bridge, SATA and SMBus controllers are the
emulated Intel Q35/ICH9 chipset; device 1 is QEMU's standard VGA adapter and
device 2 its default network card, an Intel 82574 (e1000e). The shell's
`pci` command prints the same list (see [SHELL.md](SHELL.md)).

`pci_class_name()` names the classes a PC commonly has. An unknown
subclass gets its class's name (`storage controller`, `bridge`), and an
unknown class `unknown device`.

## Verification

- **Unit tests** (`tests/unit/test_pci.c`): addresses for each field and
  their limits, the low offset bits dropped, every bus, device and function
  combination decoded back. Class names for q35's devices, the fallbacks,
  and a name for every class and subclass pair. Descriptions, including
  truncation into a small buffer and the longest one fitting
  `PCI_DESCRIPTION_SIZE`.
- **Boot test:** every boot, the fault cases included, must list exactly
  q35's six functions. The shell session types `p`, Tab (completing to
  `pci`) and Enter, and checks the list. Scanning only function 0 of each
  device on purpose made the test fail with `[pci] 4 functions found`: the
  SATA and SMBus controllers are functions 2 and 3 of device 31.

## Known limitations

- **Legacy ports only.** Only the first 256 bytes of each function's
  configuration space can be read this way. PCI Express's extended space
  needs memory-mapped access (ECAM), found through the ACPI MCFG table.
- **Little is configured.** Drivers map their own BARs; of the
  capabilities only MSI is used (`pci_enable_msi()`, one message: the
  e1000e and the AHCI controller); MSI-X
  and interrupt lines (INTx) are not.
- **Found once.** The list is from boot; hot-plugged devices are not seen.
