/*
 * drivers/usb/xhci.h - xHCI host controller driver
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Real xHCI (QEMU qemu-xhci): capability/operational/runtime registers,
 * doorbells, command ring, event ring, DCBAA, device slots, endpoint
 * transfer rings and port enumeration.
 */
#ifndef _DRIVERS_USB_XHCI_H
#define _DRIVERS_USB_XHCI_H

#include <kernel/types.h>
#include <hw/usb_core.h>

#define XHCI_MAX_SLOTS     32
#define XHCI_MAX_ENDPOINTS 16
#define XHCI_RING_TRBS     64     /* TRBs per ring (one page) */

/* Transfer ring (also used for the command ring): 64 TRBs, one page. */
struct xhci_ring {
    volatile uint32_t* trbs;
    uint32_t enqueue;             /* next TRB index to write */
    uint32_t cycle;               /* producer cycle bit */
    phys_addr_t dma;              /* physical address of the TRB array */
};

/* Bring the controller at mmio_base up. 0 on success. */
int xhci_init(uint64_t mmio_base);
/* Find any xHCI controller on PCI, init and enumerate. Returns the
 * number of devices found (<0 = error). */
int xhci_pci_init(void);
/* Ring the doorbell of (slot, endpoint) after enqueueing TRBs. */
int xhci_ring_doorbell(uint32_t slot, uint32_t endpoint);
bool xhci_is_running(void);
void xhci_shutdown(void);
int xhci_slot_count(void);
/* Drain pending event TRBs (periodic tick). */
void xhci_event_poll(void);

/* Device information for a slot. */
struct xhci_device_info {
    uint8_t slot_id;
    uint8_t address;
    uint8_t class_code;
    uint16_t vendor_id;
    uint16_t product_id;
    uint8_t max_packet_size0;
};
int xhci_device_info(uint32_t slot_id, struct xhci_device_info* out);

/* Enumerate all ports (called by xhci_pci_init, or again after plug). */
int usb_enumerate_ports(void);

#endif /* _DRIVERS_USB_XHCI_H */
