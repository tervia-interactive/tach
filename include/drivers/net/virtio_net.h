/* tach - virtio network driver */
#ifndef _DRIVERS_NET_VIRTIO_NET_H
#define _DRIVERS_NET_VIRTIO_NET_H

#include <kernel/types.h>

int virtio_net_init(void);
/* Queues one raw Ethernet frame; returns 0 or -errno. */
int virtio_net_send(const void* frame, size_t length);
/* Drains received frames; returns how many were consumed. */
int virtio_net_poll(void);
/* Dequeues one Ethernet frame (without the virtio header). Returns 1 when a
 * frame was copied, 0 when the queue is empty, -errno on error. */
int virtio_net_recv(void* buffer, size_t capacity, size_t* length);
const uint8_t* virtio_net_mac(void);
size_t virtio_net_received(void);

#endif /* _DRIVERS_NET_VIRTIO_NET_H */
