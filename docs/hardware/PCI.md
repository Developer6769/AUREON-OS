# PCI

At boot the kernel scans the PCI bus, lists every device function it finds,
and offers each to the drivers in its table.

| Component | Status |
|-----------|--------|
| Configuration address encoding, class names, descriptions (`drivers/pci/pci_config.h`, `pci_class.c`) | **Implemented and unit-tested** |
| Bus scan (`drivers/pci/pci.c`), boot log, `pci` command | **Implemented and verified in QEMU** |
| Drivers matched by ids or class, one owner per function, DMA memory (`pci_attach_drivers()`, `dma_alloc()`) | **Implemented and verified in QEMU**; matching unit-tested |
| MSI and MSI-X, one message each (`pci_enable_msi()`, `pci_enable_msix()`) | **Implemented and verified in QEMU** |
| Memory-mapped configuration (ECAM), PCI interrupt lines | Not implemented |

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
`pci` command prints the same list (see [SHELL.md](../SHELL.md)).

`pci_class_name()` names the classes a PC commonly has. An unknown
subclass gets its class's name (`storage controller`, `bridge`), and an
unknown class `unknown device`.

## Drivers

A driver is a `struct pci_driver` (`drivers/pci/pci.h`): a name, what it
matches (`PCI_MATCH_DEVICE(vendor, device)` or `PCI_MATCH_CLASS(class,
subclass, interface)`) and `attach(function)`. The kernel's table is in
`init_pci()` (`kernel/main.c`). `pci_attach_drivers()` goes through it in
order and offers each driver the functions it matches; a function belongs to
the first driver whose `attach()` returns true and is offered to no other.
`pci` shows the owner after the name: `00:1f.2 8086:2922 SATA controller
(ahci)`.

A driver switches its device on with `pci_enable()` and gets every page the
device may touch from `dma_alloc()`, which gives zeroed contiguous memory.

## DMA isolation

On a machine with Intel VT-d the kernel switches the IOMMU on before any
driver starts (`drivers/pci/iommu.c`). It reads the unit's address from the
ACPI DMAR table (`lib/acpi/dmar.c`). Each device gets a page table of its own,
which holds only:

- the pages `dma_alloc()` gave that device, at their physical addresses,
  until `dma_free()` takes them back;
- the ranges firmware reserved for that device (RMRR), unless they overlap
  memory the kernel uses.

Everything else is blocked, and a device without a driver reaches nothing.
Each blocked access raises an interrupt and is logged, up to 8 of them:
`[iommu] blocked: device 0x0020 writing 0x0000000000264000, reason 0x05`
(the device is bus, then device and function: 00:04.0).

What it does not cover:

- **Interrupts.** A device can still send any interrupt message: there is no
  interrupt remapping.
- **Devices under another unit**, usually Intel graphics: that unit stays
  off, since its device goes on showing the screen from memory that firmware
  set up.
- **Devices behind a PCI Express to PCI bridge** use the bridge's id, which
  has no page table: they do not work with the IOMMU on.
- **AMD's IOMMU**, and QEMU's legacy virtio devices, which go around VT-d.

`iommu=off` on the kernel's command line leaves it off. It has run only in
QEMU, not on hardware.

## Verification

- **DMA isolation** (`make test-iommu`): boots with `-device intel-iommu`
  and uses the disk (SATA, then NVMe) and the network. QEMU's `edu` test
  device copies to memory it was given, which must arrive, then to a page it
  was not given and to one it gave back, which must stay as they were and be
  reported (`iommu_self_test()`; a panic otherwise). `tests/unit/test_dmar.c`
  parses sound tables and 20,000 damaged ones.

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
- **One message per device.** Drivers map their own BARs. Interrupt lines
  (INTx) are not used: a device without MSI or MSI-X is polled.
- **Found once.** The list is from boot; hot-plugged devices are not seen.
