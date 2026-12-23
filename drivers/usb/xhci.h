/*
 * drivers/usb/xhci.h - USB keyboards and mice on an xHCI controller (USB 2
 * and 3), which every PC of the last ten years has.
 *
 * Devices plugged straight into the first controller's ports, at boot or
 * later; each keyboard's keys and mouse's movement go where the PS/2 ones'
 * do (drivers/input). No hubs, and no other kind of device.
 */
#ifndef AUREON_DRIVERS_USB_XHCI_H
#define AUREON_DRIVERS_USB_XHCI_H

#include <stdbool.h>

struct pci_driver;

extern const struct pci_driver xhci_driver;

/* Whether there is a controller: a keyboard may be, or come, on it. */
bool xhci_present(void);

/* Start the thread that looks after the ports, and wait (3 s at most) until
 * it has set up what is plugged in. After the scheduler and the local APIC.
 * Nothing without a controller. */
void xhci_start(void);

#endif /* AUREON_DRIVERS_USB_XHCI_H */
