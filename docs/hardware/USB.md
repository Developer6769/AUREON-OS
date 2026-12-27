# USB

Keyboards and mice on an xHCI controller (USB 2 and 3), which PCs have had
since about 2012.

| Component | Status |
|---|---|
| xHCI controller, ports, control and interrupt transfers (`drivers/usb/xhci.c`) | **Implemented and verified in QEMU** (`make test-usb`), not on hardware |
| Boot-protocol keyboards and mice (`drivers/usb/hid.c`) | **Implemented and unit-tested** |
| Hubs, storage, audio, other HID devices (tablets, game pads), older controllers (EHCI, OHCI, UHCI) | Not implemented |

## How it works

The driver attaches to the first controller of PCI class 0c:03:30. It takes
the controller over from firmware, resets it and gives it its rings, all
from `dma_alloc()`, so an IOMMU keeps it to them ([PCI.md](PCI.md)). From
then on one thread, `usb`, does everything; the interrupt (vector 0x35, MSI
or MSI-X) only wakes it.

For each port with something plugged in, at boot or later, the thread:

1. resets the port and gives the device an address;
2. reads its descriptors, looking for boot keyboards and mice
   (`hid_find()`: at most two, for a keyboard with a pointer in it);
3. sets the boot protocol and asks for reports.

A keyboard's report lists the keys that are down. `hid_keyboard_scancodes()`
compares it with the one before and writes the scancodes a PS/2 keyboard
would have sent, so the layout, Shift, Caps Lock and Ctrl+C work the same
for both ([KEYBOARD.md](KEYBOARD.md)). The thread repeats a held key after
500 ms, 25 times a second. Unplugging a keyboard lets its keys go.

`[usb] port 5: keyboard` in the boot log says what was found. Boot waits for
the first look at the ports, 3 s at most. Without a PS/2 keyboard the shell
starts if there is a USB controller.

## Verification

- `tests/unit/test_hid.c`: every key through the kernel's own scancode
  decoder, held and released keys, too many keys at once, descriptors sound
  and damaged (20,000 of each), under AddressSanitizer.
- `make test-usb`: a machine with no PS/2 controller, behind an IOMMU. Types
  with Shift, holds a key, stops a program with Ctrl+C, opens a folder in
  the desktop with the mouse, unplugs the keyboard, plugs another in and
  goes on typing.

## Known limitations

- **No hubs.** A keyboard behind a hub, a docking station or some monitors is
  not found.
- **One controller**, the first; at most 8 devices in use.
- **The boot protocol only:** no media keys, no keyboard lights, and a mouse
  that sends its wheel only outside the boot protocol has no wheel.
