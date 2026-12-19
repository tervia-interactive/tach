/* tach - virtio block driver */
#ifndef _DRIVERS_VIRTIO_BLK_H
#define _DRIVERS_VIRTIO_BLK_H

#include <kernel/types.h>

/* Probes virtio-blk PCI devices and registers each disk as vda, vdb...
 * Returns the number of disks found (0 when no device is present). */
int virtio_blk_init(void);

#endif /* _DRIVERS_VIRTIO_BLK_H */
