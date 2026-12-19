/* tach - virtio input driver */
#ifndef _DRIVERS_INPUT_VIRTIO_INPUT_H
#define _DRIVERS_INPUT_VIRTIO_INPUT_H

int virtio_input_init(void);
/* Drains pending keyboard events into the shared input queue. */
void virtio_input_poll(void);

#endif /* _DRIVERS_INPUT_VIRTIO_INPUT_H */
