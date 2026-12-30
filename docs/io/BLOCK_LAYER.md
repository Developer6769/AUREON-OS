# Block devices and the driver registry

Design for audit finding W2 (A4, A5) and roadmap P1.9. Steps 1 and 2 are
small and change no driver's behaviour; the rest builds on them.

## 1. As it was

- **Storage:** `kernel/fs/vfs.c` called `ahci_read()` and `ahci_write()`
  directly and asked `ahci_disk()` for the size. One AHCI disk was the only
  disk there could be; virtio-blk or NVMe would have meant editing the VFS.
  Nothing checked a request's range before the driver.
- **Drivers:** `kmain()` called each driver's init in a fixed order
  (`ahci_init()`, `nic_init()`, ...), and each looked through the PCI
  functions itself. Nothing recorded which driver took which device, and
  two drivers could take the same one.

## 2. Target

```
 VFS (FAT, ext2)                      kernel/fs/vfs_disk.c
   │ block_read / block_write          range checks, one place
 block devices                         kernel/fs/block.c: "ahci0", "nvme0", later "vblk0"
   │ read / write (context)
 drivers                               drivers/storage/ahci.c, nvme.c, later virtio_blk.c
   ▲ attach(function)
 PCI driver registry                   one table: class or vendor:device → driver
   ▲
 pci_scan()                            drivers/pci/pci.c
```

- `struct block_device`: name, model, sector size (512 only: what FAT and
  ext2 take), sector count, the driver's context and its read and write
  functions. Drivers register one per disk; devices are never removed (no
  hot-plug), so pointers to them stay valid without reference counts.
  `block_read()`/`block_write()` refuse empty requests, requests over 65535
  sectors and ranges past the end (with overflow) before the driver sees
  them.
- The VFS mounts the first registered device at `/disk`. Several disks need
  a volume allocated for each and paths to mount them at; the mount table is
  there (docs/io/VFS_DESIGN.md).
- `struct pci_driver`: a name, what it matches (class/subclass/interface,
  or vendor and device ids), and `attach(function)`. The registry offers
  each driver the functions it matches and records the owner; the `pci`
  command shows it.

## 3. Steps

1. **Block devices (done):** `kernel/fs/block.c`, AHCI registers `ahci0`, the
   VFS mounts through it. Unit test with a RAM disk (`test_block`).
2. **PCI driver registry (done):** `drivers/pci/pci.c`; AHCI, NVMe and the
   network cards converted. See [PCI.md](../hardware/PCI.md).
3. **virtio-blk:** a second storage driver, tested in QEMU, registering
   `vblk0`.
4. **Request queues:** a queue per device, requests completed by interrupt
   and waited for with wait queues (kernel/sched/waitq.c), so callers need not
   hold the driver's lock for the whole transfer.
5. **NVMe (done, ahead of 3 and 4):** `drivers/storage/nvme.c` registers
   `nvme0`: namespace 1, one pair of I/O queues, one command at a time,
   polled. The VFS mounts the first registered disk, so with a SATA disk
   too, that one is `/disk`.

`block_flush()` puts every finished write on the medium, past the disk's
own cache. FAT calls it at each point of its write order (docs/SECURITY.md,
"Losing power while writing").

## 4. Risks

- The VFS still holds one disk; a second registered device is not mounted
  until the mount table (VFS step 3).
- The AHCI driver serves one port; the others are not registered.
- Without an Intel IOMMU a registered device can still DMA anywhere
  ([PCI.md](../hardware/PCI.md#dma-isolation)).
