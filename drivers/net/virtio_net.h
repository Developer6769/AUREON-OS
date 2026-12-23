/*
 * drivers/net/virtio_net.h - virtio network cards (QEMU's -device
 * virtio-net-pci, also used by many cloud machines), through the legacy
 * virtio interface on I/O ports. Reached through nic.h.
 */
#ifndef AUREON_DRIVERS_NET_VIRTIO_NET_H
#define AUREON_DRIVERS_NET_VIRTIO_NET_H

struct pci_driver;

extern const struct pci_driver virtio_net_driver;

#endif /* AUREON_DRIVERS_NET_VIRTIO_NET_H */
