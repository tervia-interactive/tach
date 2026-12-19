/* tach - virtio network driver */
#ifndef _DRIVERS_NET_VIRTIO_NET_H
#define _DRIVERS_NET_VIRTIO_NET_H

#include <kernel/types.h>

int virtio_net_init(void);
/* Queues one raw Ethernet frame; returns 0 or -errno. */
int virtio_net_send(const void* frame, size_t length);
/* Drains received frames; returns how many were consumed. */
int virtio_net_poll(void);
const uint8_t* virtio_net_mac(void);
size_t virtio_net_received(void);

#endif /* _DRIVERS_NET_VIRTIO_NET_H */
