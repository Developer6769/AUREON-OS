/*
 * drivers/net/e1000.h - Intel 8257x gigabit Ethernet (e1000 and e1000e,
 * such as QEMU's q35 default, the 82574L), with legacy descriptors. Reached
 * through nic.h.
 */
#ifndef AUREON_DRIVERS_NET_E1000_H
#define AUREON_DRIVERS_NET_E1000_H

struct pci_driver;

extern const struct pci_driver e1000_driver;

#endif /* AUREON_DRIVERS_NET_E1000_H */
